cmake_minimum_required(VERSION 3.10)

if(NOT DEFINED APP_NAME)
	# RB: This sets the name of the .exe and is the only line needed for a different mod executable.
	# If you want to make a different game then you also need to change neo/framework/Licensee.h
    set(APP_NAME RBDoom3BFG)
endif()
project(${APP_NAME})

set(CMAKE_CXX_STANDARD 17)

set(CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.6")
	# set MSVC startup project
	set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT ${APP_NAME})
endif()
	
option(STANDALONE
		"Skip DOOM-3-BFG base/ folder and use content/ instead" OFF)

option(DOOM_CLASSIC
		"Build with Doom 1 & 2" ON)

option(FORCE_COLOR_OUTPUT
		"Always produce ANSI-colored output (GNU/Clang only)." OFF)

option(COMPILE_COMMANDS
		"Generate compile_commands.json" OFF)

option(USE_PRECOMPILED_HEADERS
		"Use precompiled headers during build" ON)
		
option(OPENAL
		"Use OpenAL soft instead of XAudio2" OFF)

# puncho - WP-C3e R-C3e-1: the engine's own mixer (XAudio2 sink on Windows, SDL2 sink on Linux/UNIX).
# puncho - join 91: ON by default (the user, 2026-12-13: the Steam Audio work replaces the base game's audio).
option(SOUND_MIXER
		"Use the engine's own software mixer (XAudio2 sink on Windows, SDL2 sink on Linux/UNIX)" ON)

# puncho - WP-C3e A-C3e-7: a test build of the mixer in which a freed sample's memory stays unreadable
# (each buffer on pages of its own, never committed again). For the fence's test only; needs SOUND_MIXER.
option(SOUND_MIXER_QUARANTINE
		"Test build: freed sound sample memory stays reserved and unreadable (needs SOUND_MIXER)" OFF)

option(FFMPEG
		"Use FMPEG to render Bink videos" OFF)

option(BINKDEC
		"Use included libbinkdec to render Bink videos" ON)

option(USE_MoltenVK
		"Link directly to MoltenVK library instead of Vulkan loader on macOS" OFF)

option(ONATIVE
		"Optimize for the host CPU" OFF)
		
option(WINDOWS10
		"Build for Windows 10+" ON)
		
option(USE_SYSTEM_ZLIB
         "Use the system zlib instead of the bundled one" OFF)

option(USE_SYSTEM_RAPIDJSON
         "Use the system rapidjson instead of the bundled one" OFF)

option(USE_DX12
		"Use DirectX 12" ON)

option(USE_VULKAN
		"Use Vulkan" ON)

option(USE_VMA
		"Use AMD's Vulkan Memory Allocator instead of the NVRHI builtin one" ON)

option(OPTICK
		"Enable profiling with Optick" OFF)

option(RETAIL
		"Strip certain developer features and cheats from shipping builds" OFF)

option(FLATPAK
		"Strip certain developer features and cheats from flatpak builds" OFF)
		
option(REPRODUCIBLE_BUILD
		"Replace __DATE__ and __TIME__ by hardcoded values for reproducible builds" OFF)

option(REVERSED_Z
		"Reversed-Z depth (D32S8, near at 1, infinite far at 0); shaders go to renderprogs2/<api>_rz" ON)

# puncho - SB0: the acoustic bake loads libs/steamaudio's phonon library by path at run time (dmap, phononInfo);
# the executable never links it. Effective for 64-bit Windows and Linux x64.
option(STEAMAUDIO_BAKE
		"Build the acoustic bake: the dmap bake loads Steam Audio (phonon.dll / libphonon.so) at run time (Win64 & Linux x64)" ON)

option(ENABLE_LEGACY_RESOURCES
		"Enable legacy .resources archive support" OFF)
if(ENABLE_LEGACY_RESOURCES)
	add_definitions(-DENABLE_LEGACY_RESOURCES=1)
else()
	add_definitions(-DENABLE_LEGACY_RESOURCES=0)
endif()

#set(NVRHI_INSTALL OFF)

set(CPU_TYPE "" CACHE STRING "When set, passes this string as CPU-ID which will be embedded into the binary.")

# SRS - Turn on compiler optimizations for x86 and also when cross-compiling from Apple arm64 to x86_64
if (CMAKE_SYSTEM_PROCESSOR MATCHES "(x86)|(X86)|(amd64)|(AMD64)" OR CMAKE_OSX_ARCHITECTURES MATCHES "x86_64")
	set(CPU_OPTIMIZATION "-mmmx -msse -msse2" CACHE STRING "Which CPU-specific optimizations should be used besides the compiler's default?")
endif()

# SRS - Turn on MMX/SSE intrinsics for x86 but not when cross-compiling from Apple x86_64 to arm64
if(CMAKE_SYSTEM_PROCESSOR MATCHES "(x86)|(X86)|(amd64)|(AMD64)|(e2k)|(E2K)" AND NOT CMAKE_OSX_ARCHITECTURES MATCHES "arm64")
	option(USE_INTRINSICS_SSE "Compile using x86 MMX/SSE intrinsics (e.g SSE SIMD instructions)" ON)
else()
	option(USE_INTRINSICS_SSE "Compile using x86 MMX/SSE intrinsics (e.g SSE SIMD instructions)" OFF)
endif()

# SRS - Turn on NEON intrinsics for arm but not when cross-compiling from Apple arm64 to x86_64
if(CMAKE_SYSTEM_PROCESSOR MATCHES "(arm64)|(ARM64)|(aarch64)|(AArch64)" AND NOT CMAKE_OSX_ARCHITECTURES MATCHES "x86_64")
	option(USE_INTRINSICS_NEON "Compile using arm NEON intrinsics (e.g NEON SIMD instructions)" ON)
else()
	option(USE_INTRINSICS_NEON "Compile using arm NEON intrinsics (e.g NEON SIMD instructions)" OFF)
endif()

if(FFMPEG AND BINKDEC)
	message(FATAL_ERROR "Only one of FFMPEG and BINKDEC (or neither) can be enabled at a time")
endif()

if(UNIX)
	if(NOT SOUND_MIXER)
		set(OPENAL ON)
	endif()
	set(USE_DX12 OFF)
	set(USE_VULKAN ON)
	
    # SRS - Disable precompiled headers when cross-compiling on OSX, e.g. when creating universal binaries
    #     - Also disable precompiled headers when using the Ninja Multi-Config generator on linux or macOS
    if((CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "x86_64" AND CMAKE_OSX_ARCHITECTURES MATCHES "arm64" ) OR
       (CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "arm64"  AND CMAKE_OSX_ARCHITECTURES MATCHES "x86_64") OR
       (CMAKE_GENERATOR MATCHES "Ninja Multi-Config"))
        set(USE_PRECOMPILED_HEADERS OFF)
    endif()
    
	# SRS - For single-config dev builds, define NO_MULTI_CONFIG to search for basepath up 1 dir level vs 2
    if((CMAKE_GENERATOR MATCHES "Makefiles") OR
       (CMAKE_GENERATOR MATCHES "Ninja" AND NOT CMAKE_GENERATOR MATCHES "Multi-Config"))
		add_definitions(-DNO_MULTI_CONFIG)
    endif()
endif()

if(COMPILE_COMMANDS)
	set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()

# Enforced colored output
if (CMAKE_COMPILER_IS_GNUCC)
	add_compile_options(-fdiagnostics-color=always)
elseif(CMAKE_C_COMPILER_ID MATCHES "Clang")
	add_compile_options(-fcolor-diagnostics)
endif ()

if(NOT MSVC)
	message(STATUS CMAKE_BUILD_TYPE: ${CMAKE_BUILD_TYPE})
endif()

if(CMAKE_COMPILER_IS_GNUCC OR CMAKE_C_COMPILER_ID MATCHES "Clang")

	add_compile_options(-pipe)
	#add_compile_options(-Wall)
	add_compile_options(-Werror=format-security)
	add_compile_options(-Werror=format)
	add_compile_options(-Wno-format-zero-length)
	add_compile_options(-Wno-nonnull)

	# Compiler check (needs -std=c++17 flag)
	include(CheckCXXCompilerFlag)
	CHECK_CXX_COMPILER_FLAG("-std=c++17" COMPILER_SUPPORTS_CXX17)
	if(COMPILER_SUPPORTS_CXX17)
		set(CMAKE_CXX_STANDARD 17)
		set(CMAKE_CXX_STANDARD_REQUIRED ON)
		set(CMAKE_CXX_EXTENSIONS OFF)
	else()
		message(FATAL_ERROR "The compiler ${CMAKE_CXX_COMPILER} has no C++17 support. Please use a different C++ compiler.")
	endif()

	if(CPU_TYPE)
		add_definitions(-DCPUSTRING="${CPU_TYPE}")
	endif()
	if (CPU_OPTIMIZATION)
		SEPARATE_ARGUMENTS(CPU_OPTIMIZATION)
		add_compile_options(${CPU_OPTIMIZATION})
	endif()
	if(WIN32)
		# require msvcr70.dll or newer for _aligned_malloc etc
		# I think it is from Visual C++ .NET 2002, so it should be available on any remotely modern system.
		add_definitions(-D__MSVCRT_VERSION__=0x0700)
		
		find_package(DirectX REQUIRED)
		include_directories(libs/mingw-hacks)
		include_directories(${DirectX_INCLUDE_DIR})
		add_definitions(-DUSE_XINPUT)
	endif()	
	
	#if(NOT ANDROID)
		add_definitions(-DUSE_EXCEPTIONS)
	#endif()
	
	add_compile_options(-Wno-pragmas -Wno-unused-variable -Wno-switch -Wno-unused-value -Winvalid-pch -Wno-multichar -Wundef)
	if(CMAKE_C_COMPILER_ID MATCHES "Clang")
		# add clang-specific settings for warnings (the second one make sure clang doesn't complain
		# about unknown -W flags, like -Wno-unused-but-set-variable)
		# SRS - Add -Wno-expansion-to-defined, Wno-nullability-completeness, -Wno-shorten-64-to-32 and -Wno-nontrivial-memcall to list of warning settings
		add_compile_options(-Wno-local-type-template-args -Wno-unknown-warning-option -Wno-inline-new-delete -Wno-switch-enum -Wno-expansion-to-defined -Wno-nullability-completeness -Wno-shorten-64-to-32 -Wno-nontrivial-memcall)
	endif()
	
	if(NOT CMAKE_CROSSCOMPILING AND ONATIVE)
		if(CMAKE_SYSTEM_PROCESSOR MATCHES "((powerpc|ppc)64le)|(mips64)")
			add_compile_options(-mcpu=native)
		else()
			add_compile_options(-march=native)
		endif()
	endif()

	add_compile_options(-fno-strict-aliasing)

	# in every configuration: a fused a * b + c rounds once where the SSE kernels round twice, and idSIMD_SSE
	# has to give the same joints as idSIMD_Generic (an ONATIVE debug build would fuse)
	add_compile_options(-ffp-contract=off)

	# SRS - Make sure OSX can find system headers and add support for minimum OSX runtime version
    if(APPLE)
		# SRS - CMAKE_OSX_SYSROOT and CMAKE_OSX_DEPLOYMENT_TARGET are now defined by macOS build scripts prior to execution of CMake's project() statement.
		#       This approach supports CMake 4.0+ and earlier versions. Note -isysroot and -mmacosx-version-min still required for PCH command line builds.
		if(USE_PRECOMPILED_HEADERS AND NOT CMAKE_GENERATOR MATCHES "Xcode")
			if(CMAKE_OSX_SYSROOT)
				add_compile_options(-isysroot ${CMAKE_OSX_SYSROOT})
			endif()
			if(CMAKE_OSX_DEPLOYMENT_TARGET)
				add_compile_options(-mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET})
			endif()
		endif()
		# SRS - Also add -fasm-blocks otherwise Xcode complains and -Qunused-arguments to silence MMX/SSE unused arg warnings when compiling for Apple arm64
		add_compile_options(-fasm-blocks -Qunused-arguments)
	endif()

    set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -ggdb -D_DEBUG -O0")
    #set(CMAKE_C_FLAGS_DEBUGALL "${CMAKE_C_FLAGS_DEBUGALL} -g -ggdb -D_DEBUG")
    #set(CMAKE_C_FLAGS_PROFILE "${CMAKE_C_FLAGS_PROFILE} -g -ggdb -D_DEBUG -O1 -fno-omit-frame-pointer")
	set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -O3 -fomit-frame-pointer -fno-math-errno -fno-trapping-math")
	set(CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO} -g -O3 -fomit-frame-pointer -fno-math-errno -fno-trapping-math")
	set(CMAKE_C_FLAGS_MINSIZEREL "${CMAKE_C_FLAGS_MINSIZEREL} -Os -fomit-frame-pointer -fno-math-errno -fno-trapping-math")
	
	set(CMAKE_CXX_FLAGS_DEBUG ${CMAKE_C_FLAGS_DEBUG})
	#set(CMAKE_CXX_FLAGS_DEBUGALL ${CMAKE_C_FLAGS_DEBUGALL})
	#set(CMAKE_CXX_FLAGS_PROFILE ${CMAKE_C_FLAGS_PROFILE})
	set(CMAKE_CXX_FLAGS_RELEASE ${CMAKE_C_FLAGS_RELEASE})
	set(CMAKE_CXX_FLAGS_RELWITHDEBINFO ${CMAKE_C_FLAGS_RELWITHDEBINFO})
	set(CMAKE_CXX_FLAGS_MINSIZEREL ${CMAKE_C_FLAGS_MINSIZEREL})

elseif(MSVC)
	
	# Multiprocessor support for compiling
	# /MP
	
	# /MT  use multithreaded, static runtime library
	#      (=> binary won't need MSVCP100D.dll or similar)
	# /MTd the same with debug symbols
	# /MD and /MDd - the same with dynamic runtime lib
	#     (=> MSVCP100D.dll or similar is needed to run binary)

	# Inline Function Expansion: Any Suitable (/Ob2)
	# "/Ob2",
			
	# enable Intrinsic Functions
	# "/Oi",
			
	# Omit Frame Pointers
	# "/Oy",
	
	
	set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} /D _DEBUG /MP /MDd")
	set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} /MP /Oi /Oy /MD")
	set(CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO} /MP /Oi /MDd")
	set(CMAKE_C_FLAGS_MINSIZEREL "${CMAKE_C_FLAGS_MINSIZEREL} /MP /Oi /Oy /MD")
		
	set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} /MP /MDd")
	set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /MP /Oi /Oy /MD")
	set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO} /MP /MDd")
	set(CMAKE_CXX_FLAGS_MINSIZEREL "${CMAKE_CXX_FLAGS_MINSIZEREL} /MP /Oi /Oy /MD")
		
	# RB: without /SAFESEH:NO we can't link against ffmpeg libs and VS2013 or we have to build our own
	# libs for newer compilers
	set(CMAKE_EXE_LINKER_FLAGS_DEBUG "${CMAKE_EXE_LINKER_FLAGS_DEBUG} /SAFESEH:NO")
	set(CMAKE_EXE_LINKER_FLAGS_MINSIZEREL "${CMAKE_EXE_LINKER_FLAGS_MINSIZEREL} /SAFESEH:NO")
	set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} /SAFESEH:NO")
	set(CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO "${CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO} /SAFESEH:NO")

	add_definitions(-DWIN32 
					-DNOMINMAX
					-D_WINDOWS
					-D_CRT_SECURE_NO_DEPRECATE
					-D_CRT_NONSTDC_NO_DEPRECATE
					-D_CRT_SECURE_NO_WARNINGS
					-D_MBCS
					-DUSE_EXCEPTIONS)

	if( WINDOWS10 ) # Windows RT
		add_definitions(-DUSE_WINRT)
	endif()

	if(NOT CMAKE_CL_64)
		add_definitions(-D_USE_32BIT_TIME_T)
	endif()

endif()

if (USE_INTRINSICS_SSE)
	add_definitions(-DUSE_INTRINSICS_SSE)
endif()

if (USE_INTRINSICS_NEON)
	add_definitions(-DUSE_INTRINSICS_NEON)
	add_definitions(-DSTBI_NEON)
endif()

if(STANDALONE)
	add_definitions(-DSTANDALONE)

	set(DOOM_CLASSIC OFF)
endif()

if(RETAIL)
	add_definitions(-DID_RETAIL)
endif()

if(REPRODUCIBLE_BUILD OR FLATPAK)
	# don't use __DATE__ and __TIME__ macros so builds are reproducible
	add_definitions(-DID_REPRODUCIBLE_BUILD)
endif()

# the depth convention for idlib, rbdmap and the engine ( idlib/DepthConvention.h defaults to 1 );
# compileshaders.cmake passes the same value to the shaders and picks their output directory
if(REVERSED_Z)
	add_definitions(-DID_REVERSED_Z=1)
else()
	add_definitions(-DID_REVERSED_Z=0)
endif()

# SRS - on Apple set find_package() to prefer dylibs over macOS frameworks and xcframeworks
#     - required for cmake >= 3.29 and MoltenVK, also prefers openal-soft over Apple OpenAL
if(APPLE)
	set(CMAKE_FIND_FRAMEWORK LAST)
endif()

if(USE_SYSTEM_ZLIB)
	find_package(ZLIB)
endif()

if(ZLIB_FOUND)
	set(ZLIB_LIBRARY ${ZLIB_LIBRARIES})
else()
	set(ZLIB_LIBRARY "" )
endif()

#SRS - move rapidjson before vulkan and other includes to prioritize bundled iterator fixes
if(USE_SYSTEM_RAPIDJSON)
	find_package(rapidjson)
endif()

if(RAPIDJSON_FOUND)
	include_directories("${RAPIDJSON_INCLUDE_DIRS}")
	set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${RAPIDJSON_CXX_FLAGS}")
else()
	include_directories("libs/rapidjson/include")
endif()

include_directories("libs/imgui")
include_directories("libs/mikktspace")
include_directories("libs/cgltf")
include_directories("libs/lz4")

macro(SET_OPTION option value)
  set(${option} ${value} CACHE "" INTERNAL FORCE)
endmacro()

if(USE_VULKAN)
	# RB: moved this above the general Vulkan part so glslang does not include Vulkan SDK headers
	# which causes all kinds of weird segmentation faults because struct sizes don't match

	# Use FindVulkan module added with CMAKE 3.7
	if(NOT CMAKE_VERSION VERSION_LESS 3.7.0)
		message( STATUS "Using module to find Vulkan and components" )
		list(APPEND Vulkan_COMPONENTS dxc)
	    if(APPLE AND USE_MoltenVK)
			list(APPEND Vulkan_COMPONENTS MoltenVK)
    	endif()
		find_package(Vulkan OPTIONAL_COMPONENTS ${Vulkan_COMPONENTS})
	endif()

	if(NOT Vulkan_FOUND)
		message(FATAL_ERROR "Could not find Vulkan library!")
		#find_library(Vulkan_LIBRARY NAMES vulkan-1 vulkan PATHS ${CMAKE_SOURCE_DIR}/libs/vulkan)
		#if(Vulkan_LIBRARY)
		#	set(Vulkan_FOUND ON)
		#	message("Using bundled Vulkan library version")
		#endif()
	else()
		include_directories(${Vulkan_INCLUDE_DIRS})

		# SRS - ShaderMake uses DXC_CUSTOM_PATH as fallback if dxc for SPIRV not found by other means
		if(Vulkan_dxc_exe_FOUND AND NOT DXC_CUSTOM_PATH)
			get_filename_component(DXC_CUSTOM_PATH ${Vulkan_dxc_EXECUTABLE} DIRECTORY)
		endif()

        if(APPLE)
            # SRS - Enable Beta extensions for Vulkan portability subset features on macOS
            add_definitions(-DVK_ENABLE_BETA_EXTENSIONS)
            # SRS - Optionally link directly to MoltenVK headers/library for runtime config functions on OSX
            if(USE_MoltenVK)
            	if(Vulkan_MoltenVK_FOUND)
					add_definitions(-DUSE_MoltenVK)
                	include_directories(${Vulkan_MoltenVK_INCLUDE_DIR})
                	set(Vulkan_LIBRARY ${Vulkan_MoltenVK_LIBRARY} CACHE FILEPATH "Path to MoltenVK library." FORCE)
                else()
		            message(FATAL_ERROR "Must define VULKAN_SDK location if USE_MoltenVK option enabled!")
                endif()
			else()
				# If using Xcode and the Vulkan loader's environment variables are defined, make them available within Xcode scheme
				if(CMAKE_GENERATOR MATCHES "Xcode")
					if(DEFINED ENV{VK_ADD_LAYER_PATH})
						set(CMAKE_XCODE_SCHEME_ENVIRONMENT "${CMAKE_XCODE_SCHEME_ENVIRONMENT};VK_ADD_LAYER_PATH=$ENV{VK_ADD_LAYER_PATH}")
					endif()
					if(DEFINED ENV{VK_ICD_FILENAMES})
						set(CMAKE_XCODE_SCHEME_ENVIRONMENT "${CMAKE_XCODE_SCHEME_ENVIRONMENT};VK_ICD_FILENAMES=$ENV{VK_ICD_FILENAMES}")
					endif()
					if(DEFINED ENV{VK_DRIVER_FILES})
						set(CMAKE_XCODE_SCHEME_ENVIRONMENT "${CMAKE_XCODE_SCHEME_ENVIRONMENT};VK_DRIVER_FILES=$ENV{VK_DRIVER_FILES}")
					endif()
				endif()
            endif()
		endif()
		message(STATUS "Using Vulkan: " ${Vulkan_LIBRARY})
	endif()
	
	# Eric: For use with SDL2/Vulkan
	if(UNIX)
        # SRS - For UNIX-like target OSs use the generic SDL Vulkan platform
        add_definitions(-DVULKAN_USE_PLATFORM_SDL)
	elseif(WIN32)
		add_definitions(-DVK_USE_PLATFORM_WIN32_KHR)
	endif()

	# SRS - Add support for vma allocator vs. NVRHI builtin allocator
	if(USE_VMA)
		add_definitions(-DUSE_AMD_ALLOCATOR)
		include_directories("libs/vma/include")
		file(GLOB VMA_INCLUDES libs/vma/include/*.h)
		source_group("libs\\vma" FILES ${VMA_INCLUDES})
	endif()

endif()

set(NVRHI_WITH_DX11 "${USE_DX11}" CACHE BOOL "" FORCE)
set(NVRHI_WITH_DX12 "${USE_DX12}" CACHE BOOL "" FORCE)
set(NVRHI_WITH_VULKAN "${USE_VULKAN}" CACHE BOOL "" FORCE)

set(NVRHI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/extern/nvrhi)
add_subdirectory(${NVRHI_DIR})
add_definitions(-DUSE_NVRHI)

set(SHADERMAKE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/extern/ShaderMake)
add_subdirectory(${SHADERMAKE_DIR})

if(USE_DX12)
	# SRS - ShaderMake now finds dxc for DXIL when required
	set(USE_DXIL_ON_DX12 TRUE CACHE BOOL "Use DXC to compile DXIL shaders on DX12 - otherwise FXC and DXBC")
endif()

include_directories(${NVRHI_DIR}/include)
include_directories(${SHADERMAKE_DIR}/include)

include_directories("libs/optick")

if(OPTICK)
	file(GLOB OPTICK_INCLUDES libs/optick/*.h)
	file(GLOB OPTICK_SOURCES libs/optick/*.cpp)

	source_group("libs\\optick" FILES ${OPTICK_INCLUDES})
	source_group("libs\\optick" FILES ${OPTICK_SOURCES})
endif()

add_subdirectory(idlib)
# idlib/precompiled.h includes framework/File_SaveGame.h (<zlib.h>); keep PRIVATE so rbdmap inherits zero zlib include paths.
if(ZLIB_FOUND)
	target_include_directories(idlib PRIVATE ${ZLIB_INCLUDE_DIRS})
else()
	target_include_directories(idlib PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/libs/zlib")
endif()
option(SJ_BUILD_TESTS "Build sunkJolt harness and Jolt unit tests" OFF)
if(SJ_BUILD_TESTS)
	set_property(SOURCE d3xp/physics/Physics_SJColliders.cpp APPEND PROPERTY COMPILE_DEFINITIONS SJ_HOST_TESTS)
	enable_testing()
endif()
add_subdirectory(sunkjolt)

if(USE_INTRINSICS_SSE)
	add_subdirectory(libs/moc)
	set(MASKED_OCCLUSION_LIBRARY MaskedOcclusionCulling)
endif()

if(USE_INTRINSICS_SSE OR USE_INTRINSICS_NEON)
	add_subdirectory(libs/ispc_texcomp)
	set(ISPC_TEXCOMP_LIBRARY ispc_texcomp)

	#set(ISPC_TEXCOMP_LIBRARY Compressonator_MD)
	#link_directories(${CMAKE_CURRENT_SOURCE_DIR}/libs/compressonator/lib)
endif()

# RB: there haven't been requests for a separate map compiler executable by macOS users
# and it is ok to not support it until someone also supports TrenchBroomBFG on macOS
if(NOT APPLE AND NOT FLATPAK)
	add_subdirectory(tools/compilers)
	# the bake program of the AAS router's lists, which the map compiler starts after an AAS compile
	add_subdirectory(libs/aasrouterbake)
endif()
option(BUILD_GLTFCONV "Build rbgltfconv standalone glTF 2.0 asset converter" ON)
if(BUILD_GLTFCONV)
	add_subdirectory(tools/gltfconv)
endif()
option(BUILD_SMFPACK "Build smfpack standalone SMF1 pack archive tool" ON)
# Always add tools/smfpack so smfpack_lib is built for engine auto-packing even when BUILD_SMFPACK is OFF
add_subdirectory(tools/smfpack)

# Add zlib include directory only after tools/compilers so rbdmap inherits zero zlib include paths.
if(ZLIB_FOUND)
	include_directories(${ZLIB_INCLUDE_DIRS})
else()
	include_directories("libs/zlib")
endif()

file(GLOB NATVIS_SOURCES .natvis)

file(GLOB AAS_INCLUDES aas/*.h)
file(GLOB AAS_SOURCES aas/*.cpp)

file(GLOB CM_INCLUDES cm/*.h)
file(GLOB CM_SOURCES cm/*.cpp)

file(GLOB FRAMEWORK_INCLUDES framework/*.h)
file(GLOB FRAMEWORK_SOURCES framework/*.cpp)

file(GLOB FRAMEWORK_DECLS_INCLUDES framework/Decl*.h)
file(GLOB FRAMEWORK_DECLS_SOURCES framework/Decl*.cpp)

list(REMOVE_ITEM FRAMEWORK_INCLUDES ${FRAMEWORK_DECLS_INCLUDES})
list(REMOVE_ITEM FRAMEWORK_SOURCES ${FRAMEWORK_DECLS_SOURCES})
if(NOT ENABLE_LEGACY_RESOURCES)
	list(REMOVE_ITEM FRAMEWORK_INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/framework/File_Resource.h")
	list(REMOVE_ITEM FRAMEWORK_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/framework/File_Resource.cpp")
endif()

file(GLOB FRAMEWORK_IMGUI_INCLUDES imgui/*.h)
file(GLOB FRAMEWORK_IMGUI_SOURCES imgui/*.cpp)

file(GLOB RENDERER_INCLUDES renderer/*.h)
file(GLOB RENDERER_SOURCES renderer/*.cpp)
file(GLOB RENDERER_COLOR_INCLUDES renderer/Color/*.h)
file(GLOB RENDERER_COLOR_SOURCES renderer/Color/*.cpp)
file(GLOB RENDERER_DXT_INCLUDES renderer/DXT/*.h)
file(GLOB RENDERER_DXT_SOURCES renderer/DXT/*.cpp)


file(GLOB RENDERER_NVRHI_INCLUDES renderer/NVRHI/*.h)
file(GLOB RENDERER_NVRHI_SOURCES renderer/NVRHI/*.cpp)
file(GLOB RENDERER_PASSES_INCLUDES renderer/Passes/*.h)
file(GLOB RENDERER_PASSES_SOURCES renderer/Passes/*.cpp)

file(GLOB IRRXML_INCLUDES libs/irrxml/src/*.h)
file(GLOB IRRXML_SOURCES libs/irrxml/src/*.cpp)

file(GLOB IMGUI_INCLUDES libs/imgui/*.h)
file(GLOB IMGUI_SOURCES libs/imgui/*.cpp)

file(GLOB STB_INCLUDES libs/stb/*.h)

file(GLOB MESA_INCLUDES libs/mesa/*.h)

file(GLOB TINYEXR_INCLUDES libs/tinyexr/*.h)

file(GLOB MIKKTSPACE_INCLUDES libs/mikktspace/*.h)
file(GLOB MIKKTSPACE_SOURCES libs/mikktspace/*.c)

set(CGLTF_INCLUDES libs/cgltf/cgltf.h)
set(CGLTF_SOURCES libs/cgltf/cgltf_impl.c)

set(LZ4_INCLUDES libs/lz4/lz4.h libs/lz4/lz4hc.h)
set(LZ4_SOURCES libs/lz4/lz4.c libs/lz4/lz4hc.c)

#puncho - C1-K (WP-C1 R-C1-2): PFFFT, vendored but for R-R4-10's setup checks (SOURCE.txt). C files, compiled outside
# the precompiled header (below). Its NEON path needs the define; without it an ARM64 build gets the scalar path.
file(GLOB PFFFT_INCLUDES libs/pffft/*.h libs/pffft/simd/*.h)
file(GLOB PFFFT_SOURCES libs/pffft/*.c)
if(USE_INTRINSICS_NEON)
	set_source_files_properties(${PFFFT_SOURCES} PROPERTIES COMPILE_DEFINITIONS PFFFT_ENABLE_NEON)
endif()


if (NOT ZLIB_FOUND)
	file(GLOB ZLIB_INCLUDES libs/zlib/*.h)
	file(GLOB ZLIB_SOURCES libs/zlib/*.c)
else()
	set(ZLIB_INCLUDES "")
	set(ZLIB_SOURCES "")
endif()

if(BINKDEC)
	file(GLOB BINKDEC_INCLUDES libs/libbinkdec/include/*.h)
	file(GLOB BINKDEC_SOURCES libs/libbinkdec/src/*.c libs/libbinkdec/src/*.cpp)
	add_definitions(-DUSE_BINKDEC)
	include_directories("libs/libbinkdec/include")
endif()

set(SOUND_INCLUDES
	sound/snd_local.h
	sound/snd_acousticfile.h
	sound/snd_acoustics.h
	sound/snd_occlusion.h
	sound/snd_occlusion_local.h
	sound/snd_reverb.h
	sound/snd_reverb_local.h
	sound/snd_emitter_local.h
	sound/snd_world_local.h
	sound/snd_system_local.h
	sound/snd_convolver.h
	sound/snd_irbuilder.h
	sound/snd_hdr.h
	sound/snd_master.h
	sound/sound.h
	sound/SoundSampleBinary.h
	sound/SoundVoice.h
	sound/WaveFile.h
	sound/CinematicAudio.h)
	
set(SOUND_SOURCES
	sound/snd_acoustics.cpp
	sound/snd_mixrecord.cpp
	sound/snd_decoder.cpp
	sound/snd_emitter.cpp
	sound/snd_emitter_channel.cpp
	sound/snd_occlusion.cpp
	sound/snd_reverb.cpp
	sound/snd_convolver.cpp
	sound/snd_irbuilder.cpp
	sound/snd_hdr.cpp
	sound/snd_master.cpp
	sound/snd_shader.cpp
	sound/snd_system.cpp
	sound/snd_world.cpp
	sound/SoundSampleBinary.cpp
	sound/SoundVoice.cpp
	sound/WaveFile.cpp)
	
set(XAUDIO2_INCLUDES
	sound/XAudio2/XA2_SoundHardware.h
	sound/XAudio2/XA2_SoundSample.h
	sound/XAudio2/XA2_SoundVoice.h
	sound/XAudio2/XA2_CinematicAudio.h)
	
set(XAUDIO2_SOURCES
	sound/XAudio2/XA2_SoundHardware.cpp
	sound/XAudio2/XA2_SoundSample.cpp
	sound/XAudio2/XA2_SoundVoice.cpp
	sound/XAudio2/XA2_CinematicAudio.cpp)

# puncho - WP-C3e R-C3e-1: with SOUND_MIXER the sample, voice, hardware and cinematic classes are the mixer's;
# platform sink/cinematic sources (XAudio2 on MSVC, SDL2 on UNIX) are appended per platform below.
# The plain DSP files are compiled only here: an OFF build keeps its exact object set (DR-305).
set(HRTF_TABLE_CIPIC124 sound/snd_hrtf_cipic124.cpp)

set(SOUND_MIXER_INCLUDES
	sound/snd_voice.h
	sound/snd_mixer.h
	sound/snd_mixlink.h
	sound/snd_reverbmix.h
	sound/snd_roomroute.h
	sound/snd_roomsend.h
	sound/snd_hrtf.h
	sound/snd_fielddecode.h
	sound/Mixer/MX_SoundSample.h
	sound/Mixer/MX_SoundVoice.h
	sound/Mixer/MX_SoundHardware.h
	sound/Mixer/MX_SoundHardware_local.h
	sound/Mixer/MX_CinematicAudio.h)

set(SOUND_MIXER_SOURCES
	sound/snd_voice.cpp
	sound/snd_mixer.cpp
	sound/snd_mixlink.cpp
	sound/snd_reverbmix.cpp
	sound/snd_roomroute.cpp
	sound/snd_hrtf.cpp
	sound/snd_fielddecode.cpp
	${HRTF_TABLE_CIPIC124}
	sound/Mixer/MX_SoundSample.cpp
	sound/Mixer/MX_SoundVoice.cpp
	sound/Mixer/MX_SoundHardware.cpp
	sound/Mixer/MX_SoundHardware_rooms.cpp
	sound/Mixer/MX_SoundHardware_hud.cpp
	sound/Mixer/MX_CinematicAudio.cpp
	sound/snd_occlusion_walls.cpp
	sound/snd_occlusion_routes.cpp
	sound/snd_occlusion_ways.cpp
	sound/snd_reverb_rooms.cpp
	sound/snd_reverb_echoes.cpp
	sound/snd_world_diag.cpp
	sound/snd_system_distance.cpp)

# puncho - WP-C3b R-C3b-14, WP-C3e R-C3e-1: the three plain files' results were shown with a multiply and an add
# never fused; that is their own option in every configuration, whatever the build's flags become.
if(MSVC)
	set_source_files_properties(sound/snd_voice.cpp sound/snd_mixer.cpp sound/snd_mixlink.cpp sound/snd_reverbmix.cpp sound/snd_roomroute.cpp sound/snd_hrtf.cpp sound/snd_fielddecode.cpp ${HRTF_TABLE_CIPIC124} PROPERTIES COMPILE_OPTIONS "/fp:precise")
else()
	set_source_files_properties(sound/snd_voice.cpp sound/snd_mixer.cpp sound/snd_mixlink.cpp sound/snd_reverbmix.cpp sound/snd_roomroute.cpp sound/snd_hrtf.cpp sound/snd_fielddecode.cpp ${HRTF_TABLE_CIPIC124} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()
	
set(OPENAL_INCLUDES
	sound/OpenAL/AL_SoundHardware.h
	sound/OpenAL/AL_SoundSample.h
	sound/OpenAL/AL_SoundVoice.h
	sound/OpenAL/AL_CinematicAudio.h)
	
set(OPENAL_SOURCES
	sound/OpenAL/AL_SoundHardware.cpp
	sound/OpenAL/AL_SoundSample.cpp
	sound/OpenAL/AL_SoundVoice.cpp
	sound/OpenAL/AL_CinematicAudio.cpp)

set(STUBAUDIO_INCLUDES
	sound/stub/SoundStub.h)

set(STUBAUDIO_SOURCES
	sound/stub/SoundSample.cpp)
	
set(OGGVORBIS_INCLUDES
	libs/oggvorbis/ogg/ogg.h
	libs/oggvorbis/ogg/os_types.h)
	
set(OGGVORBIS_SOURCES
	libs/oggvorbis/oggsrc/bitwise.c
	libs/oggvorbis/oggsrc/framing.c
	
	libs/oggvorbis/vorbissrc/mdct.c
	libs/oggvorbis/vorbissrc/smallft.c
	libs/oggvorbis/vorbissrc/block.c
	libs/oggvorbis/vorbissrc/envelope.c
	libs/oggvorbis/vorbissrc/windowvb.c
	libs/oggvorbis/vorbissrc/lsp.c
	libs/oggvorbis/vorbissrc/lpc.c
	libs/oggvorbis/vorbissrc/analysis.c
	libs/oggvorbis/vorbissrc/synthesis.c
	libs/oggvorbis/vorbissrc/psy.c
	libs/oggvorbis/vorbissrc/info.c
	libs/oggvorbis/vorbissrc/floor1.c
	libs/oggvorbis/vorbissrc/floor0.c
	libs/oggvorbis/vorbissrc/res0.c
	libs/oggvorbis/vorbissrc/mapping0.c
	libs/oggvorbis/vorbissrc/registry.c
	libs/oggvorbis/vorbissrc/codebook.c
	libs/oggvorbis/vorbissrc/sharedbook.c
	libs/oggvorbis/vorbissrc/lookup.c
	libs/oggvorbis/vorbissrc/bitrate.c
	libs/oggvorbis/vorbissrc/vorbisfile.c)

file(GLOB RAPIDJSON_INCLUDES libs/rapidjson/include/rapidjson/*.h)
	
file(GLOB SYS_INCLUDES sys/*.h)
file(GLOB SYS_SOURCES sys/*.cpp)

if(NOT USE_DX12)
	get_filename_component(devicemanager_dx12_cpp_full_path ${CMAKE_CURRENT_SOURCE_DIR}/sys/DeviceManager_DX12.cpp ABSOLUTE)
	list(REMOVE_ITEM SYS_SOURCES "${devicemanager_dx12_cpp_full_path}")
endif()

if(NOT USE_VULKAN)
	get_filename_component(devicemanager_vk_cpp_full_path ${CMAKE_CURRENT_SOURCE_DIR}/sys/DeviceManager_VK.cpp ABSOLUTE)
	list(REMOVE_ITEM SYS_SOURCES "${devicemanager_vk_cpp_full_path}")
endif()

file(GLOB UI_INCLUDES ui/*.h)
file(GLOB UI_SOURCES ui/*.cpp)

file(GLOB SWF_INCLUDES swf/*.h)
file(GLOB SWF_SOURCES swf/*.cpp)

set(GAMED3XP_INCLUDES
	d3xp/Achievements.h
	d3xp/Actor.h
	d3xp/AF.h
	d3xp/AFEntity.h
	d3xp/AimAssist.h
	d3xp/BrittleFracture.h
	d3xp/Camera.h
	d3xp/Camera_local.h
	d3xp/Destructible.h
	d3xp/Destructible_local.h
	d3xp/DynamicBounce.h
	d3xp/Entity.h
	d3xp/Entity_local.h
	d3xp/EntityHot.h
	d3xp/Game_interest.h
	d3xp/EnvironmentProbe.h
	d3xp/FluidAperture.h
	d3xp/FluidContainer.h
	d3xp/FluidContainer_local.h
	d3xp/FluidEntities.h
	d3xp/FluidGrid.h
	d3xp/FluidGrid_local.h
	d3xp/FluidReactions.h
	d3xp/FluidSystem.h
	d3xp/FluidVisuals.h
	d3xp/FluidVisuals_local.h
	d3xp/Fx.h
	d3xp/Game.h
	d3xp/GameEdit.h
	d3xp/Game_local.h
	d3xp/Game_local_priv.h
	d3xp/Grabber.h
	d3xp/IK.h
	d3xp/Item.h
	d3xp/Leaderboards.h
	d3xp/Light.h
	d3xp/Misc.h
	d3xp/MediaVolumeEntity.h	# TRACK M ( WP-B1 ): func_mediavolume, a fog placement
	d3xp/FxVolumeEntity.h		# WP-SPRITE-FX ( Stage 4 ): fx_volume / func_fx_volume
	d3xp/FuncCloth.h			# GX1-2: brush-authored GPU cloth panel
	d3xp/Moveable.h
	d3xp/Mover.h
	d3xp/Mover_local.h
	d3xp/MultiplayerGame.h
	d3xp/Player.h
	d3xp/Player_local.h
	d3xp/PlayerIcon.h
	d3xp/PlayerView.h
	d3xp/PredictedValue.h
	d3xp/Projectile.h
	d3xp/Projectile_local.h
	d3xp/Pvs.h
	d3xp/SecurityCamera.h
	d3xp/SmokeParticles.h
	d3xp/Sound.h
	d3xp/StaticPropTable.h
	d3xp/Target.h
	d3xp/Trigger.h
	d3xp/Weapon.h
	d3xp/Weapon_local.h
	d3xp/WorldSpawn.h)
	
set(GAMED3XP_SOURCES
	d3xp/Achievements.cpp
	d3xp/Actor.cpp
	d3xp/Actor_events.cpp
	d3xp/AF.cpp
	d3xp/AFEntity.cpp
	d3xp/AFEntity_vehicles.cpp
	d3xp/AimAssist.cpp
	d3xp/BrittleFracture.cpp
	d3xp/Camera.cpp
	d3xp/Camera_gltf.cpp
	d3xp/Destructible.cpp
	d3xp/Destructible_break.cpp
	d3xp/DynamicBounce.cpp
	d3xp/Entity.cpp
	d3xp/Entity_physics.cpp
	d3xp/Entity_events.cpp
	d3xp/Entity_network.cpp
	d3xp/EntityPasses.cpp
	d3xp/EnvironmentProbe.cpp
	d3xp/FluidAperture.cpp
	d3xp/FluidContainer.cpp
	d3xp/FluidContainer_world.cpp
	d3xp/FluidEntities.cpp
	d3xp/FluidGrid.cpp
	d3xp/FluidGrid_step.cpp
	d3xp/FluidGrid_bodies.cpp
	d3xp/FluidGrid_snapshot.cpp
	d3xp/FluidGrid_tests.cpp
	d3xp/FluidReactions.cpp
	d3xp/FluidVisuals.cpp
	d3xp/FluidVisuals_mesh.cpp
	d3xp/FluidVisuals_fx.cpp
	d3xp/Fx.cpp
	d3xp/GameEdit.cpp
	d3xp/GameSpawnVerify.cpp
	d3xp/GameVerify.cpp
	d3xp/Corpse.cpp
	d3xp/Game_local.cpp
	d3xp/Game_local_frame.cpp
	d3xp/Game_local_spawn.cpp
	d3xp/Game_local_world.cpp
	d3xp/Game_local_obstacles.cpp
	d3xp/Game_local_obstacles_tests.cpp
	d3xp/Game_transition.cpp
	d3xp/Game_interest.cpp
	d3xp/Game_network.cpp
	d3xp/Grabber.cpp
	d3xp/IK.cpp
	d3xp/Item.cpp
	d3xp/Leaderboards.cpp
	d3xp/Light.cpp
	d3xp/Misc.cpp
	d3xp/Misc_static.cpp
	d3xp/Misc_effects.cpp
	d3xp/MediaVolumeEntity.cpp	# TRACK M ( WP-B1 )
	d3xp/FxVolumeEntity.cpp		# WP-SPRITE-FX ( Stage 4 )
	d3xp/FuncCloth.cpp			# GX1-2: brush-authored GPU cloth panel
	d3xp/Moveable.cpp
	d3xp/Mover.cpp
	d3xp/Mover_binary.cpp
	d3xp/Mover_periodic.cpp
	d3xp/MultiplayerGame.cpp
	d3xp/Player.cpp
	d3xp/Player_inventory.cpp
	d3xp/Player_weapon.cpp
	d3xp/Player_move.cpp
	d3xp/Player_combat.cpp
	d3xp/Player_network.cpp
	d3xp/PlayerIcon.cpp
	d3xp/PlayerView.cpp
	d3xp/precompiled.cpp
	d3xp/Projectile.cpp
	d3xp/Projectile_types.cpp
	d3xp/Pvs.cpp
	d3xp/SecurityCamera.cpp
	d3xp/SmokeParticles.cpp
	d3xp/Sound.cpp
	d3xp/StaticPropTable.cpp
	d3xp/Target.cpp
	d3xp/Trigger.cpp
	d3xp/Weapon.cpp
	d3xp/Weapon_events.cpp
	d3xp/WorldSpawn.cpp)

file(GLOB GAMED3XP_AI_INCLUDES d3xp/ai/*.h)
file(GLOB GAMED3XP_AI_SOURCES d3xp/ai/*.cpp)

file(GLOB GAMED3XP_ANIM_INCLUDES d3xp/anim/*.h)
file(GLOB GAMED3XP_ANIM_SOURCES d3xp/anim/*.cpp)

file(GLOB GAMED3XP_GAMESYS_INCLUDES d3xp/gamesys/*.h)
set(GAMED3XP_GAMESYS_SOURCES
	#d3xp/gamesys/Callbacks.cpp
	d3xp/gamesys/Class.cpp
	#d3xp/gamesys/DebugGraph.cpp
	d3xp/gamesys/Event.cpp
	d3xp/gamesys/CorpseFixture.cpp
	d3xp/gamesys/MapGraphCheck.cpp
	d3xp/gamesys/MapGraph.cpp
	d3xp/gamesys/MapGraphCmds.cpp
	d3xp/gamesys/MapGraphDirector.cpp
	d3xp/gamesys/MapGraphRecord.cpp
	d3xp/gamesys/MapLandmarks.cpp
	d3xp/gamesys/Record.cpp
	d3xp/gamesys/WorldStore.cpp
	d3xp/gamesys/WorldStoreRecord.cpp
	d3xp/gamesys/SaveGame.cpp
	d3xp/gamesys/StreamTrace.cpp
	d3xp/gamesys/SysCmds.cpp
	d3xp/gamesys/SysCmds_tools.cpp
	d3xp/gamesys/SysCmds_tests.cpp
	d3xp/gamesys/SysCmds_tests_aas.cpp
	d3xp/gamesys/SysCmds_tests_physics.cpp
	d3xp/gamesys/SysCmds_tests_fluid.cpp
	d3xp/gamesys/SysCvar.cpp
	#d3xp/gamesys/TypeInfo.cpp
	)

file(GLOB GAMED3XP_MENUS_INCLUDES d3xp/menus/*.h)
file(GLOB GAMED3XP_MENUS_SOURCES d3xp/menus/*.cpp)
	
file(GLOB GAMED3XP_PHYSICS_INCLUDES d3xp/physics/*.h)
file(GLOB GAMED3XP_PHYSICS_SOURCES d3xp/physics/*.cpp)

file(GLOB GAMED3XP_SCRIPT_INCLUDES d3xp/script/*.h)
file(GLOB GAMED3XP_SCRIPT_SOURCES d3xp/script/*.cpp)

file(GLOB COMPILER_INCLUDES tools/compilers/*.h)
set(COMPILER_ROOT_SOURCES tools/compilers/ToolCancelGuard.cpp)

file(GLOB COMPILER_AAS_INCLUDES tools/compilers/aas/*.h)
file(GLOB COMPILER_AAS_SOURCES tools/compilers/aas/*.cpp)

file(GLOB COMPILER_DMAP_INCLUDES tools/compilers/dmap/*.h)
file(GLOB COMPILER_DMAP_SOURCES tools/compilers/dmap/*.cpp)

set(TOOLS_INCLUDES tools/edit_public.h)

file(GLOB IMGUI_EDITOR_INCLUDES tools/imgui/*.h)
file(GLOB IMGUI_EDITOR_SOURCES tools/imgui/*.cpp)

file(GLOB IMGUI_EDITOR_LIGHT_INCLUDES tools/imgui/lighteditor/*.h)
file(GLOB IMGUI_EDITOR_LIGHT_SOURCES tools/imgui/lighteditor/*.cpp)

file(GLOB IMGUI_EDITOR_SOUND_INCLUDES tools/imgui/soundeditor/*.h)
file(GLOB IMGUI_EDITOR_SOUND_SOURCES tools/imgui/soundeditor/*.cpp)

file(GLOB IMGUI_EDITOR_UTIL_INCLUDES tools/imgui/util/*.h)
file(GLOB IMGUI_EDITOR_UTIL_SOURCES tools/imgui/util/*.cpp)

file(GLOB DOOMCLASSIC_INCLUDES ../doomclassic/doom/*.h)
file(GLOB DOOMCLASSIC_SOURCES ../doomclassic/doom/*.cpp)

set(DOOMCLASSIC_STUBAUDIO_SOURCES ../doomclassic/doom/i_sound_stub.cpp)
set(DOOMCLASSIC_OPENAL_SOURCES ../doomclassic/doom/i_sound_openal.cpp)
set(DOOMCLASSIC_XAUDIO2_SOURCES ../doomclassic/doom/i_sound_win32.cpp)

list(REMOVE_ITEM DOOMCLASSIC_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../doomclassic/doom/i_sound_stub.cpp)
list(REMOVE_ITEM DOOMCLASSIC_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../doomclassic/doom/i_sound_openal.cpp)
list(REMOVE_ITEM DOOMCLASSIC_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../doomclassic/doom/i_sound_win32.cpp)

file(GLOB TIMIDITY_INCLUDES libs/timidity/*.h)
file(GLOB TIMIDITY_SOURCES libs/timidity/*.cpp)

file(GLOB_RECURSE WIN32_INCLUDES sys/win32/*.h)
set(WIN32_SOURCES
	sys/win32/win_glimp.cpp
	sys/win32/win_input.cpp
	sys/win32/win_main.cpp
	sys/win32/win_shared.cpp
	sys/win32/win_snd.cpp
	sys/win32/win_syscon.cpp
	sys/win32/win_taskkeyhook.cpp
	sys/win32/win_wndproc.cpp)

if(MSVC)
	list(APPEND WIN32_SOURCES sys/win32/win_cpu.cpp)
endif()

set(WIN32_RESOURCES
	sys/win32/rc/res/doom.ico
	sys/win32/rc/doom.rc
	)

file(GLOB POSIX_INCLUDES sys/posix/*.h)
file(GLOB POSIX_SOURCES sys/posix/*.cpp)

file(GLOB COMMON_INCLUDES sys/common/*.h)
file(GLOB COMMON_SOURCES sys/common/*.cpp)

file(GLOB SDL_INCLUDES sys/sdl/*.h)
file(GLOB SDL_SOURCES sys/sdl/*.cpp)

source_group("engine\\aas" FILES ${AAS_INCLUDES})
source_group("engine\\aas" FILES ${AAS_SOURCES})

source_group("engine\\cm" FILES ${CM_INCLUDES})
source_group("engine\\cm" FILES ${CM_SOURCES})

source_group("engine\\framework" FILES ${FRAMEWORK_INCLUDES})
source_group("engine\\framework" FILES ${FRAMEWORK_SOURCES})

source_group("engine\\decls" FILES ${FRAMEWORK_DECLS_INCLUDES})
source_group("engine\\decls" FILES ${FRAMEWORK_DECLS_SOURCES})

source_group("engine\\imgui" FILES ${FRAMEWORK_IMGUI_INCLUDES})
source_group("engine\\imgui" FILES ${FRAMEWORK_IMGUI_SOURCES})

source_group("engine\\renderer" FILES ${RENDERER_INCLUDES})
source_group("engine\\renderer" FILES ${RENDERER_SOURCES})

source_group("engine\\renderer\\Color" FILES ${RENDERER_COLOR_INCLUDES})
source_group("engine\\renderer\\Color" FILES ${RENDERER_COLOR_SOURCES})

source_group("engine\\renderer\\DXT" FILES ${RENDERER_DXT_INCLUDES})
source_group("engine\\renderer\\DXT" FILES ${RENDERER_DXT_SOURCES})

source_group("engine\\renderer\\NVRHI" FILES ${RENDERER_NVRHI_INCLUDES})
source_group("engine\\renderer\\NVRHI" FILES ${RENDERER_NVRHI_SOURCES})

source_group("engine\\renderer\\Passes" FILES ${RENDERER_PASSES_INCLUDES})
source_group("engine\\renderer\\Passes" FILES ${RENDERER_PASSES_SOURCES})

source_group("engine\\sys\\win32" FILES ${WIN32_INCLUDES})
source_group("engine\\sys\\win32" FILES ${WIN32_SOURCES})
source_group("engine\\sys\\win32\\Resources" FILES ${WIN32_RESOURCES})

source_group("engine\\sys\\posix" FILES ${POSIX_INCLUDES})
source_group("engine\\sys\\posix" FILES ${POSIX_SOURCES})

source_group("engine\\sys\\common" FILES ${COMMON_INCLUDES})
source_group("engine\\sys\\common" FILES ${COMMON_SOURCES})

source_group("engine\\sys\\sdl" FILES ${SDL_INCLUDES})
source_group("engine\\sys\\sdl" FILES ${SDL_SOURCES})

source_group("engine\\sound" FILES ${SOUND_INCLUDES})
source_group("engine\\sound" FILES ${SOUND_SOURCES})

source_group("engine\\sound\\XAudio2" FILES ${XAUDIO2_INCLUDES})
source_group("engine\\sound\\XAudio2" FILES ${XAUDIO2_SOURCES})

source_group("engine\\sound\\Mixer" FILES sound/Mixer/MX_SoundSample.h sound/Mixer/MX_SoundSample.cpp sound/Mixer/MX_SoundVoice.h sound/Mixer/MX_SoundVoice.cpp sound/Mixer/MX_SoundHardware.h sound/Mixer/MX_SoundHardware_local.h sound/Mixer/MX_SoundHardware.cpp sound/Mixer/MX_SoundHardware_rooms.cpp sound/Mixer/MX_SoundHardware_hud.cpp sound/Mixer/MX_SoundSink_SDL.h sound/Mixer/MX_SoundSink_SDL.cpp sound/Mixer/MX_CinematicAudio.h sound/Mixer/MX_CinematicAudio.cpp)
source_group("engine\\sound\\XAudio2" FILES sound/XAudio2/XA2_SoundSink.h sound/XAudio2/XA2_SoundSink.cpp)

source_group("engine\\sound\\OpenAL" FILES ${OPENAL_INCLUDES})
source_group("engine\\sound\\OpenAL" FILES ${OPENAL_SOURCES})

source_group("engine\\sound\\stub" FILES ${STUBAUDIO_INCLUDES})
source_group("engine\\sound\\stub" FILES ${STUBAUDIO_SOURCES})

source_group("engine\\ui" FILES ${UI_INCLUDES})
source_group("engine\\ui" FILES ${UI_SOURCES})

source_group("engine\\ui-flash" FILES ${SWF_INCLUDES})
source_group("engine\\ui-flash" FILES ${SWF_SOURCES})

source_group("engine\\sys" FILES ${SYS_INCLUDES})
source_group("engine\\sys" FILES ${SYS_SOURCES})

source_group("libs\\irrxml" FILES ${IRRXML_INCLUDES})
source_group("libs\\irrxml" FILES ${IRRXML_SOURCES})

source_group("libs\\imgui" FILES ${IMGUI_INCLUDES})
source_group("libs\\imgui" FILES ${IMGUI_SOURCES})

source_group("libs\\stb" FILES ${STB_INCLUDES})

source_group("libs\\mesa" FILES ${MESA_INCLUDES})

source_group("libs\\tinyexr" FILES ${TINYEXR_INCLUDES})

source_group("libs\\mikktspace" FILES ${MIKKTSPACE_INCLUDES})
source_group("libs\\mikktspace" FILES ${MIKKTSPACE_SOURCES})

source_group("libs\\cgltf" FILES ${CGLTF_INCLUDES})
source_group("libs\\cgltf" FILES ${CGLTF_SOURCES})

source_group("libs\\lz4" FILES ${LZ4_INCLUDES})
source_group("libs\\lz4" FILES ${LZ4_SOURCES})

source_group("libs\\pffft" FILES ${PFFFT_INCLUDES})
source_group("libs\\pffft" FILES ${PFFFT_SOURCES})

source_group("libs\\libbinkdec" FILES ${BINKDEC_INCLUDES})
source_group("libs\\libbinkdec" FILES ${BINKDEC_SOURCES})

source_group("libs\\zlib" FILES ${ZLIB_INCLUDES})
source_group("libs\\zlib" FILES ${ZLIB_SOURCES})

source_group("libs\\rapidjson" FILES ${RAPIDJSON_INCLUDES})

source_group("libs\\oggvorbis" FILES ${OGGVORBIS_INCLUDES})
source_group("libs\\oggvorbis" FILES ${OGGVORBIS_SOURCES})

source_group("libs\\timidity" FILES ${TIMIDITY_INCLUDES})
source_group("libs\\timidity" FILES ${TIMIDITY_SOURCES})

source_group("doomclassic" FILES ${DOOMCLASSIC_INCLUDES})
source_group("doomclassic" FILES ${DOOMCLASSIC_SOURCES})

source_group("doomclassic" FILES ${DOOMCLASSIC_STUBAUDIO_SOURCES})
source_group("doomclassic" FILES ${DOOMCLASSIC_OPENAL_SOURCES})
source_group("doomclassic" FILES ${DOOMCLASSIC_XAUDIO2_SOURCES})

source_group("game-d3xp" FILES ${GAMED3XP_INCLUDES})
source_group("game-d3xp" FILES ${GAMED3XP_SOURCES})

source_group("game-d3xp\\ai" FILES ${GAMED3XP_AI_INCLUDES})
source_group("game-d3xp\\ai" FILES ${GAMED3XP_AI_SOURCES})

source_group("game-d3xp\\anim" FILES ${GAMED3XP_ANIM_INCLUDES})
source_group("game-d3xp\\anim" FILES ${GAMED3XP_ANIM_SOURCES})

source_group("game-d3xp\\gamesys" FILES ${GAMED3XP_GAMESYS_INCLUDES})
source_group("game-d3xp\\gamesys" FILES ${GAMED3XP_GAMESYS_SOURCES})

source_group("game-d3xp\\menus" FILES ${GAMED3XP_MENUS_INCLUDES})
source_group("game-d3xp\\menus" FILES ${GAMED3XP_MENUS_SOURCES})

source_group("game-d3xp\\physics" FILES ${GAMED3XP_PHYSICS_INCLUDES})
source_group("game-d3xp\\physics" FILES ${GAMED3XP_PHYSICS_SOURCES})

source_group("game-d3xp\\script" FILES ${GAMED3XP_SCRIPT_INCLUDES})
source_group("game-d3xp\\script" FILES ${GAMED3XP_SCRIPT_SOURCES})

source_group("tools\\compilers" FILES ${COMPILER_INCLUDES} ${COMPILER_ROOT_SOURCES})

source_group("tools\\compilers\\aasbuild" FILES ${COMPILER_AAS_INCLUDES})
source_group("tools\\compilers\\aasbuild" FILES ${COMPILER_AAS_SOURCES})

source_group("tools\\compilers\\dmap" FILES ${COMPILER_DMAP_INCLUDES})
source_group("tools\\compilers\\dmap" FILES ${COMPILER_DMAP_SOURCES})

source_group("tools" FILES ${TOOLS_INCLUDES})

source_group("tools\\imgui" FILES ${IMGUI_EDITOR_INCLUDES})
source_group("tools\\imgui" FILES ${IMGUI_EDITOR_SOURCES})

source_group("tools\\imgui\\lighteditor" FILES ${IMGUI_EDITOR_LIGHT_INCLUDES})
source_group("tools\\imgui\\lighteditor" FILES ${IMGUI_EDITOR_LIGHT_SOURCES})

source_group("tools\\imgui\\soundeditor" FILES ${IMGUI_EDITOR_SOUND_INCLUDES})
source_group("tools\\imgui\\soundeditor" FILES ${IMGUI_EDITOR_SOUND_SOURCES})

source_group("tools\\imgui\\util" FILES ${IMGUI_EDITOR_UTIL_INCLUDES})
source_group("tools\\imgui\\util" FILES ${IMGUI_EDITOR_UTIL_SOURCES})

set(RBDOOM3_INCLUDES
			${AAS_INCLUDES}
			${CM_INCLUDES}
			${FRAMEWORK_INCLUDES}
			${FRAMEWORK_DECLS_INCLUDES}
			${RENDERER_INCLUDES}
			${RENDERER_COLOR_INCLUDES}
			${RENDERER_DXT_INCLUDES}
			${RENDERER_PASSES_INCLUDES}
			
			${IRRXML_INCLUDES}
			${FRAMEWORK_IMGUI_INCLUDES}
			${IMGUI_INCLUDES}
			${STB_INCLUDES}
			${MESA_INCLUDES}
			${TINYEXR_INCLUDES}
			${MIKKTSPACE_INCLUDES}
			${CGLTF_INCLUDES}
			${LZ4_INCLUDES}
			${PFFFT_INCLUDES}
			${ZLIB_INCLUDES}
			${BINKDEC_INCLUDES}
			${RAPIDJSON_INCLUDES}
			${SOUND_INCLUDES}
			${OGGVORBIS_INCLUDES}
			${VMA_INCLUDES}
			${OPTICK_INCLUDES}
			${UI_INCLUDES}
			${SWF_INCLUDES}
			${COMMON_INCLUDES}
			
			${COMPILER_INCLUDES}
			${COMPILER_AAS_INCLUDES} ${COMPILER_AAS_SOURCES}
			${COMPILER_DMAP_INCLUDES} ${COMPILER_DMAP_SOURCES}
			
			${TOOLS_INCLUDES}
			${IMGUI_EDITOR_INCLUDES}
			${IMGUI_EDITOR_LIGHT_INCLUDES}
			${IMGUI_EDITOR_SOUND_INCLUDES}
			${IMGUI_EDITOR_UTIL_INCLUDES}
			
			${GAMED3XP_INCLUDES}
			${GAMED3XP_AI_INCLUDES} 
			${GAMED3XP_ANIM_INCLUDES} 
			${GAMED3XP_GAMESYS_INCLUDES} 
			${GAMED3XP_MENUS_INCLUDES}
			${GAMED3XP_PHYSICS_INCLUDES}
			${GAMED3XP_SCRIPT_INCLUDES}
			)
			
set(RBDOOM3_SOURCES
			${NATVIS_SOURCES}
			${AAS_SOURCES}
			${CM_SOURCES}
			${FRAMEWORK_SOURCES}
			${FRAMEWORK_DECLS_SOURCES} 
			${RENDERER_SOURCES}
			${RENDERER_COLOR_SOURCES}
			${RENDERER_DXT_SOURCES}
			${RENDERER_PASSES_SOURCES}
			${IRRXML_SOURCES}
			${FRAMEWORK_IMGUI_SOURCES}
			${IMGUI_SOURCES}
			${MIKKTSPACE_SOURCES}
			${CGLTF_SOURCES}
			${LZ4_SOURCES}
			${PFFFT_SOURCES}
			${ZLIB_SOURCES}
			${BINKDEC_SOURCES}
			${SOUND_SOURCES}
			${OGGVORBIS_SOURCES}
			${OPTICK_SOURCES}
			${UI_SOURCES}
			${SWF_SOURCES}
			${COMMON_SOURCES}
			
			${COMPILER_ROOT_SOURCES}
			${COMPILER_AAS_SOURCES}
			${COMPILER_DMAP_SOURCES}
			
			${IMGUI_EDITOR_SOURCES}
			${IMGUI_EDITOR_LIGHT_SOURCES}
			${IMGUI_EDITOR_SOUND_SOURCES}
			${IMGUI_EDITOR_UTIL_SOURCES}
			
			${GAMED3XP_SOURCES}
			${GAMED3XP_AI_SOURCES}
			${GAMED3XP_ANIM_SOURCES}
			${GAMED3XP_GAMESYS_SOURCES}
			${GAMED3XP_MENUS_SOURCES}
			${GAMED3XP_PHYSICS_SOURCES}
			${GAMED3XP_SCRIPT_SOURCES}
			)

macro(AddSubdirectory dirName)
	file(GLOB DIR_INCLUDES ${dirName}/*.h)
	file(GLOB DIR_SOURCES ${dirName}/*.cpp)

	source_group(${dirName} FILES ${DIR_INCLUDES})
	source_group(${dirName} FILES ${DIR_SOURCES})

	list(APPEND RBDOOM3_INCLUDES ${DIR_INCLUDES})
	list(APPEND RBDOOM3_SOURCES ${DIR_SOURCES})
endmacro()

AddSubdirectory( tools/imgui/afeditor )
AddSubdirectory( bridge )

if(DOOM_CLASSIC)
	add_definitions(-DUSE_DOOMCLASSIC)

	list(APPEND RBDOOM3_INCLUDES ${DOOMCLASSIC_INCLUDES})
	list(APPEND RBDOOM3_INCLUDES ${TIMIDITY_INCLUDES})
	
	list(APPEND RBDOOM3_SOURCES ${DOOMCLASSIC_SOURCES})
	list(APPEND RBDOOM3_SOURCES ${TIMIDITY_SOURCES})
endif()

add_definitions(-D__DOOM__)
				

include_directories(
			.
			idlib
            )

if(MSVC)
	
	if(WINDOWS10)
		set(DirectX_LIBRARIES
			dinput8
			dsound
			dxguid
			#dxerr
			Xinput
			xaudio2.lib
			)
	else()
		find_package(DirectX REQUIRED)
		include_directories(${DirectX_INCLUDE_DIR})
	endif()
	
	# puncho - merge review G1: the NVRHI back end serves both APIs; it was left out of a build with Vulkan alone
	if(USE_DX12 OR USE_VULKAN)
		list(APPEND RBDOOM3_INCLUDES ${RENDERER_NVRHI_INCLUDES})
		list(APPEND RBDOOM3_SOURCES ${RENDERER_NVRHI_SOURCES})
	endif()
	
	if(OPENAL)
		add_definitions(-DUSE_OPENAL)
	
		include_directories(${CMAKE_CURRENT_SOURCE_DIR}/libs/openal-soft/include)
		
		if(CMAKE_CL_64)
			link_directories(${CMAKE_CURRENT_SOURCE_DIR}/libs/openal-soft/lib/win64)
		else()
			link_directories(${CMAKE_CURRENT_SOURCE_DIR}/libs/openal-soft/lib/win32)
		endif()
		
		list(APPEND RBDOOM3_INCLUDES ${OPENAL_INCLUDES})
		list(APPEND RBDOOM3_SOURCES	${OPENAL_SOURCES})
		if(DOOM_CLASSIC)
			list(APPEND RBDOOM3_SOURCES	${DOOMCLASSIC_OPENAL_SOURCES})
		endif()		
		
		set(OpenAL_LIBRARIES
			OpenAL32)
			
		if(CMAKE_CL_64)
			install(FILES libs/openal-soft/lib/bin/win64/OpenAL32.dll DESTINATION .)
		else()
			install(FILES libs/openal-soft/lib/bin/win32/OpenAL32.dll DESTINATION .)
			install(FILES libs/openal-soft/lib/bin/win32/OpenAL32.pdb DESTINATION .)
		endif()
	elseif(SOUND_MIXER)
		# puncho - WP-C3e R-C3e-1: the definition is given only here, so that an OFF build's are what they were
		add_definitions(-DUSE_SOUND_MIXER)
		if(SOUND_MIXER_QUARANTINE)
			add_definitions(-DSND_MIX_QUARANTINE)
		endif()

		list(APPEND RBDOOM3_INCLUDES ${SOUND_MIXER_INCLUDES} sound/XAudio2/XA2_SoundSink.h sound/XAudio2/XA2_CinematicAudio.h)
		list(APPEND RBDOOM3_SOURCES	${SOUND_MIXER_SOURCES} sound/XAudio2/XA2_SoundSink.cpp sound/XAudio2/XA2_CinematicAudio.cpp)

		if(DOOM_CLASSIC)
			list(APPEND RBDOOM3_SOURCES	${DOOMCLASSIC_XAUDIO2_SOURCES})
		endif()
	else()
		list(APPEND RBDOOM3_INCLUDES ${XAUDIO2_INCLUDES})
		list(APPEND RBDOOM3_SOURCES	${XAUDIO2_SOURCES})

		if(DOOM_CLASSIC)
			list(APPEND RBDOOM3_SOURCES	${DOOMCLASSIC_XAUDIO2_SOURCES})
		endif()
	endif()

	# puncho - SB0: headers only; no import library, no delayimp, no /DELAYLOAD (R-SB0-14).
	# The bake is built in only when phonon.h and phonon_version.h are on disk at configure time;
	# without them the engine builds in the "built without the acoustic bake" form and phononInfo says so.
	set(STEAMAUDIO_BAKE_IN_BUILD OFF)
	if(STEAMAUDIO_BAKE AND CMAKE_CL_64)
		if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/libs/steamaudio/include/phonon.h AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/libs/steamaudio/include/phonon_version.h)
			set(STEAMAUDIO_BAKE_IN_BUILD ON)
			add_definitions(-DUSE_STEAMAUDIO_BAKE)
			include_directories(libs/steamaudio/include)
		else()
			message(WARNING "STEAMAUDIO_BAKE: libs/steamaudio/include/phonon.h or phonon_version.h not found (run libs/steamaudio/build_phonon.cmd); the engine is built without the acoustic bake")
		endif()
	endif()

	if(FFMPEG)
		add_definitions(-DUSE_FFMPEG)
	
		if(CMAKE_CL_64)
			include_directories(libs/ffmpeg-win64/include)
			include_directories(libs/ffmpeg-win64/include/libswscale)
			include_directories(libs/ffmpeg-win64/include/libavformat)
			include_directories(libs/ffmpeg-win64/include/libavdevice)
			include_directories(libs/ffmpeg-win64/include/libavcodec)
			include_directories(libs/ffmpeg-win64/include/libswresample)
			
			link_directories(${CMAKE_CURRENT_SOURCE_DIR}/libs/ffmpeg-win64/lib)
		else()
			include_directories(libs/ffmpeg-win32/include)
			include_directories(libs/ffmpeg-win32/include/libswscale)
			include_directories(libs/ffmpeg-win32/include/libavformat)
			include_directories(libs/ffmpeg-win32/include/libavdevice)
			include_directories(libs/ffmpeg-win32/include/libavcodec)
			include_directories(libs/ffmpeg-win32/include/libswresample)
			
			link_directories(${CMAKE_CURRENT_SOURCE_DIR}/libs/ffmpeg-win32/lib)
		endif()
		
		set(FFmpeg_LIBRARIES
				avcodec
				avformat
				avutil
				swscale
				swresample)
		
	endif()
	
	list(APPEND RBDOOM3_INCLUDES
		${SYS_INCLUDES} 
		${WIN32_INCLUDES})
		
	list(APPEND RBDOOM3_SOURCES
		${SYS_SOURCES}
		${WIN32_SOURCES})

	list(REMOVE_DUPLICATES RBDOOM3_SOURCES)
	
	if(USE_PRECOMPILED_HEADERS) 
		set(RBDOOM3_PRECOMPILED_SOURCES ${RBDOOM3_SOURCES})
		list(REMOVE_ITEM RBDOOM3_PRECOMPILED_SOURCES ${TIMIDITY_SOURCES} ${ZLIB_SOURCES} ${BINKDEC_SOURCES} ${IMGUI_SOURCES} ${MIKKTSPACE_SOURCES} ${CGLTF_SOURCES} ${LZ4_SOURCES} ${OGGVORBIS_SOURCES} ${OPTICK_SOURCES})
		#puncho - C1-K, C2-I, H1-W, M1-K (EC-2): PFFFT is C, and the four step 3 files include no precompiled.h
		list(REMOVE_ITEM RBDOOM3_PRECOMPILED_SOURCES ${PFFFT_SOURCES} sound/snd_convolver.cpp sound/snd_irbuilder.cpp sound/snd_hdr.cpp sound/snd_master.cpp sound/snd_voice.cpp sound/snd_mixer.cpp sound/snd_mixlink.cpp sound/snd_reverbmix.cpp sound/snd_roomroute.cpp sound/snd_hrtf.cpp sound/snd_fielddecode.cpp ${HRTF_TABLE_CIPIC124})
		list(REMOVE_ITEM RBDOOM3_PRECOMPILED_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/renderer/DXT/DXTDecoder.cpp)
		list(REMOVE_ITEM RBDOOM3_PRECOMPILED_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/renderer/DXT/DXTEncoder.cpp)
		list(REMOVE_ITEM RBDOOM3_PRECOMPILED_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/renderer/DXT/DXTEncoder_SSE2.cpp)
	
		#foreach( src_file ${RBDOOM3_PRECOMPILED_SOURCES} )
		#	message(STATUS "-include precompiled.h for ${src_file}")
		#endforeach()
	
		set_source_files_properties(
			${RBDOOM3_PRECOMPILED_SOURCES}
			PROPERTIES
			COMPILE_FLAGS "/Yuprecompiled.h"
			OBJECT_DEPENDS "precompiled.pch"
		)
		
		set_source_files_properties(framework/precompiled.cpp
			PROPERTIES
			COMPILE_FLAGS "/Ycprecompiled.h"
			OBJECT_OUTPUTS "precompiled.pch"
		)
	endif()
	
	# SRS - disable certain MSVC warnings for select third-party source libraries, consider updating versions in the future?
	set_source_files_properties(
			${OGGVORBIS_SOURCES}
			PROPERTIES
			COMPILE_FLAGS "/wd4101 /wd4267"	# C4101: unreferenced local variable, C4267: type conversion with possible loss of data
			)
	set_source_files_properties(
			${CGLTF_SOURCES}
			${LZ4_SOURCES}
			PROPERTIES
			COMPILE_FLAGS "/W0"
			)
	
	list(APPEND RBDOOM3_SOURCES ${WIN32_RESOURCES})
	
	add_executable(${APP_NAME} WIN32 ${RBDOOM3_INCLUDES} ${RBDOOM3_SOURCES})
	add_dependencies(${APP_NAME} idlib)
    
    if(USE_DX12)
		add_dependencies(${APP_NAME} nvrhi_d3d12)
	endif()
	
	if(USE_VULKAN)
		add_dependencies(${APP_NAME} nvrhi_vk)
	endif()
	target_link_libraries(${APP_NAME}
		idlib
		smfpack_lib
		${DirectX_LIBRARIES}
		dbghelp
		#eaxguid
		iphlpapi
		winmm
		wsock32
		Shlwapi
		${Vulkan_LIBRARIES}
		${OpenAL_LIBRARIES}
		${FFmpeg_LIBRARIES}
        ${ZLIB_LIBRARY}
		${CMAKE_DL_LIBS}
		)
		
	# The stock code is written for the stack of the original project: a 16 MB reserve with a 64 KB commit
	# ( idlib/sys/win32/win_thread.cpp says so ). Left at the linker's 1 MB, idFileSystemLocal::WriteResourcePacks
	# ( 1.3 MB of locals, the buildGame command ) could not be entered at all, and idRenderProgManager::Init used
	# 748 KB of it at every start. A reserve is address space, not memory; the commit stays small because every
	# thread would be charged it. The engine's own threads pass their reserve themselves and are not changed.
	set_property(TARGET ${APP_NAME} APPEND_STRING PROPERTY LINK_FLAGS " /STACK:16777216,65536")
	
	# set MSVC default debug directory on executable	
	if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.8")
		set_target_properties(${APP_NAME} PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/..")
	endif()

	# puncho - SB0: phonon.dll beside the dev executable, where PhononApi_Load looks for it.
	# No install() rule: a packaged game has no phonon.dll (R-SB0-19, C-SB95).
	# Without the DLL on disk at configure time the copy is left out and the build still succeeds;
	# phononInfo then prints "phonon: ... not found". Re-run cmake once the DLL exists.
	# A build without the headers has no loader, so nothing is copied.
	if(STEAMAUDIO_BAKE_IN_BUILD)
		if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/libs/steamaudio/bin/win64/phonon.dll)
			add_custom_command(TARGET ${APP_NAME} POST_BUILD
				COMMAND ${CMAKE_COMMAND} -E copy_if_different
					${CMAKE_CURRENT_SOURCE_DIR}/libs/steamaudio/bin/win64/phonon.dll
					$<TARGET_FILE_DIR:${APP_NAME}>
				COMMENT "Copying phonon.dll beside ${APP_NAME}")
		else()
			message(WARNING "STEAMAUDIO_BAKE: libs/steamaudio/bin/win64/phonon.dll not found; it is not copied beside ${APP_NAME}, and the acoustic bake reports it missing at run time")
		endif()
	endif()

	if(NOT RETAIL)
		target_compile_definitions(${APP_NAME} PRIVATE SINK_SOURCE_BASE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../base")
	endif()

	#CMAKE_BINARY_DIR
	if(CMAKE_CL_64)
		install(TARGETS ${APP_NAME}
			RUNTIME DESTINATION .)
	else()
		install(TARGETS ${APP_NAME}
			RUNTIME DESTINATION .)
	endif()	
	if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../base/renderprogs2/spirv_rz")
		install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../base/renderprogs2/spirv_rz"
			DESTINATION base/renderprogs2)
	endif()
	if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../base/renderprogs2/dxil_rz")
		install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../base/renderprogs2/dxil_rz"
			DESTINATION base/renderprogs2)
	endif()

else()

	list(APPEND RBDOOM3_SOURCES
		${SYS_INCLUDES} ${SYS_SOURCES})
	
	if(UNIX)
		if(FFMPEG)
			find_package(FFMPEG REQUIRED)
			add_definitions(-DUSE_FFMPEG)
			
			include_directories(${FFMPEG_INCLUDE_DIR})
		endif()

		find_package(SDL2 REQUIRED)
		include_directories(${SDL2_INCLUDE_DIRS})
		set(SDLx_LIBRARY ${SDL2_LIBRARIES})

        if(APPLE)
			list(REMOVE_ITEM POSIX_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/sys/posix/platform_linux.cpp)
		else()
			list(REMOVE_ITEM POSIX_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/sys/posix/platform_osx.cpp)
		endif()

		list(APPEND RBDOOM3_SOURCES
			${POSIX_INCLUDES} ${POSIX_SOURCES}
			${SDL_INCLUDES} ${SDL_SOURCES})
			
		if(SOUND_MIXER)
			if(OPENAL)
				message(WARNING "Both SOUND_MIXER=ON and OPENAL=ON are set on UNIX; SOUND_MIXER takes precedence. Pass -DSOUND_MIXER=OFF to build OpenAL.")
			endif()
			add_definitions(-DUSE_SOUND_MIXER -DMX_NO_XAUDIO2)
			if(SOUND_MIXER_QUARANTINE)
				add_definitions(-DSND_MIX_QUARANTINE)
			endif()
			list(APPEND RBDOOM3_INCLUDES ${SOUND_MIXER_INCLUDES} sound/Mixer/MX_SoundSink_SDL.h)
			list(APPEND RBDOOM3_SOURCES ${SOUND_MIXER_SOURCES} sound/Mixer/MX_SoundSink_SDL.cpp)
			if(DOOM_CLASSIC)
				list(APPEND RBDOOM3_SOURCES	${DOOMCLASSIC_STUBAUDIO_SOURCES})
			endif()
		elseif(OPENAL)
			find_package(OpenAL REQUIRED)
			add_definitions(-DUSE_OPENAL)

			# SRS - Added support for OpenAL Soft headers on OSX (vs default macOS SDK headers)
            if(APPLE AND NOT OPENAL_INCLUDE_DIR MATCHES "SDKs/MacOSX.*\.sdk")
				include_directories(${OPENAL_INCLUDE_DIR})
				add_definitions(-DUSE_OPENAL_SOFT_INCLUDES)
			endif()

			list(APPEND RBDOOM3_INCLUDES ${OPENAL_INCLUDES})
			list(APPEND RBDOOM3_SOURCES ${OPENAL_SOURCES})
				
			if(DOOM_CLASSIC)
				list(APPEND RBDOOM3_SOURCES	${DOOMCLASSIC_OPENAL_SOURCES})
			endif()
		else()
			list(APPEND RBDOOM3_INCLUDES ${STUBAUDIO_INCLUDES})
			list(APPEND RBDOOM3_SOURCES ${STUBAUDIO_SOURCES})
			
			if(DOOM_CLASSIC)
				list(APPEND RBDOOM3_SOURCES	${DOOMCLASSIC_STUBAUDIO_SOURCES})
			endif()
		endif()

		set(STEAMAUDIO_BAKE_IN_BUILD OFF)
		if(STEAMAUDIO_BAKE AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
			if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/libs/steamaudio/include/phonon.h AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/libs/steamaudio/include/phonon_version.h)
				set(STEAMAUDIO_BAKE_IN_BUILD ON)
				add_definitions(-DUSE_STEAMAUDIO_BAKE)
				include_directories(libs/steamaudio/include)
			else()
				message(WARNING "STEAMAUDIO_BAKE: libs/steamaudio/include/phonon.h or phonon_version.h not found; the engine is built without the acoustic bake")
			endif()
		endif()
		
		if(USE_VULKAN)
            list(APPEND RBDOOM3_INCLUDES ${RENDERER_NVRHI_INCLUDES})
            list(APPEND RBDOOM3_SOURCES ${RENDERER_NVRHI_SOURCES})

            #set(Vulkan_LIBRARIES ${Vulkan_LIBRARY})
        endif()
			
	endif()

	list(REMOVE_DUPLICATES RBDOOM3_SOURCES)

	# SRS - disable certain gcc/clang warnings for select third-party source libraries, consider updating versions in the future?
	if(ZLIB_SOURCES)
		set_source_files_properties(
				${ZLIB_SOURCES}
				PROPERTIES
				COMPILE_FLAGS "-Wno-stringop-overread -Wno-deprecated-non-prototype -Wno-old-style-definition"
				)
	endif()
	set_source_files_properties(
			${CGLTF_SOURCES}
			${LZ4_SOURCES}
			PROPERTIES
			COMPILE_FLAGS "-w"
			)
		
	# SRS - if using gcc compiler enable gnu extensions for ##__VA_ARGS__ support within optick profiler (i.e. __STRICT_ANSI__ not set)
	if(CMAKE_COMPILER_IS_GNUCC AND OPTICK_SOURCES)
		set_source_files_properties(
				${OPTICK_SOURCES}
				PROPERTIES
				COMPILE_FLAGS "-std=gnu++${CMAKE_CXX_STANDARD}"
				)
	endif()
	
	if(MACOSX_BUNDLE)
		# define contents of macOS app bundle Resources folder
		set(MACOS_RESOURCES sys/posix/res/Doom3BFG.icns ../base)
		source_group("Resources" FILES ${MACOS_RESOURCES})
		set_source_files_properties(${MACOS_RESOURCES} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)

		# enable Xcode to display the icons file properly
		set_source_files_properties(sys/posix/res/Doom3BFG.icns PROPERTIES XCODE_EXPLICIT_FILE_TYPE .icns)

		# add macOS bundle properties to executable
		set(MACOSX_BUNDLE_BUNDLE_NAME RBDoom-3-BFG)
		set(MACOSX_BUNDLE_BUNDLE_VERSION 1.6.0)
		set(MACOSX_BUNDLE_SHORT_VERSION_STRING 1.6.0)
		set(MACOSX_BUNDLE_ICON_FILE Doom3BFG.icns)
		set(MACOSX_BUNDLE_INFO_STRING "")					# to be added by author if desired
		set(MACOSX_BUNDLE_COPYRIGHT "")						# to be added by author if desired

		add_executable(${APP_NAME} MACOSX_BUNDLE ${MACOS_RESOURCES} ${RBDOOM3_INCLUDES} ${RBDOOM3_SOURCES})
	else()
		add_executable(${APP_NAME} WIN32 ${RBDOOM3_INCLUDES} ${RBDOOM3_SOURCES})
	endif()

	if(USE_VULKAN)
        add_dependencies(${APP_NAME} nvrhi_vk)
    endif()

	if(STEAMAUDIO_BAKE_IN_BUILD)
		if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/libs/steamaudio/bin/linux64/libphonon.so)
			add_custom_command(TARGET ${APP_NAME} POST_BUILD
				COMMAND ${CMAKE_COMMAND} -E copy_if_different
					"${CMAKE_CURRENT_SOURCE_DIR}/libs/steamaudio/bin/linux64/libphonon.so"
					"$<TARGET_FILE_DIR:${APP_NAME}>/libphonon.so"
				COMMENT "Copying libphonon.so beside ${APP_NAME}")
		else()
			message(WARNING "STEAMAUDIO_BAKE: libs/steamaudio/bin/linux64/libphonon.so not found; it is not copied beside ${APP_NAME}, and the acoustic bake reports it missing at run time")
		endif()
	endif()

	if(USE_PRECOMPILED_HEADERS)
		target_precompile_headers(${APP_NAME} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_CURRENT_SOURCE_DIR}/idlib/precompiled.h>")
		set(_rbdoom3_skip_pch
			${TIMIDITY_SOURCES} ${ZLIB_SOURCES} ${BINKDEC_SOURCES} ${IMGUI_SOURCES}
			${MIKKTSPACE_SOURCES} ${CGLTF_SOURCES} ${LZ4_SOURCES} ${OGGVORBIS_SOURCES}
			${OPTICK_SOURCES} ${PFFFT_SOURCES}
			sound/snd_convolver.cpp sound/snd_irbuilder.cpp sound/snd_hdr.cpp
			sound/snd_master.cpp sound/snd_voice.cpp sound/snd_mixer.cpp
			sound/snd_mixlink.cpp sound/snd_reverbmix.cpp sound/snd_roomroute.cpp
			sound/snd_hrtf.cpp sound/snd_fielddecode.cpp ${HRTF_TABLE_CIPIC124}
			"${CMAKE_CURRENT_SOURCE_DIR}/renderer/DXT/DXTDecoder.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/renderer/DXT/DXTEncoder.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/renderer/DXT/DXTEncoder_SSE2.cpp"
		)
		set_source_files_properties(${_rbdoom3_skip_pch} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
	endif()

	if(NOT WIN32)
        if(NOT APPLE)
			set(RT_LIBRARY rt)
		endif()

		target_link_libraries(${APP_NAME}
			idlib
			smfpack_lib
			${Vulkan_LIBRARY}
			pthread
			${RT_LIBRARY}
			${SDLx_LIBRARY}
			${FFMPEG_LIBRARIES}
            ${ZLIB_LIBRARY}
	    	${CMAKE_DL_LIBS}
			)
		if(OPENAL AND NOT SOUND_MIXER)
			target_link_libraries(${APP_NAME} ${OPENAL_LIBRARY})
		endif()
	else()
		target_link_libraries(${APP_NAME} smfpack_lib)
	endif()
endif()

if(USE_DX12)
	target_compile_definitions(${APP_NAME} PUBLIC USE_DX12=1)
	target_link_libraries(${APP_NAME} nvrhi_d3d12)
endif()

if(USE_DXIL_ON_DX12)
	target_compile_definitions(${APP_NAME} PRIVATE USE_DXIL_ON_DX12=1)
endif()

if(USE_VULKAN)
	target_compile_definitions(${APP_NAME} PUBLIC USE_VK=1)
	target_link_libraries(${APP_NAME} nvrhi_vk)
endif()

if(OPTICK)
	target_compile_definitions(${APP_NAME} PUBLIC USE_OPTICK=1)
else()
	target_compile_definitions(${APP_NAME} PUBLIC USE_OPTICK=0)
endif()

# needs to come after nvrhi_d3d11 etc. for link order
target_link_libraries(${APP_NAME} nvrhi "$<LINK_ONLY:sunkjolt>")
target_link_libraries(${APP_NAME} ShaderMakeBlob ${MASKED_OCCLUSION_LIBRARY} ${ISPC_TEXCOMP_LIBRARY})

add_subdirectory(shaders)
add_dependencies(Shaders ShaderMake)
add_dependencies(${APP_NAME} Shaders ${MASKED_OCCLUSION_LIBRARY} ${ISPC_TEXCOMP_LIBRARY})

# Sink Render Bridge (SRB) - zero-dependency C99 client static library & headless smoke test
add_library(sink_bridge_client STATIC
	bridge/sink_render_bridge.h
	bridge/sink_bridge_protocol.h
	bridge/client/sink_bridge_client.c
)
set_target_properties( sink_bridge_client PROPERTIES C_STANDARD 11 )
target_include_directories(sink_bridge_client PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/bridge)

add_executable(srb_smoke_test bridge/test/srb_smoke_test.cpp)
target_link_libraries(srb_smoke_test PRIVATE sink_bridge_client)


