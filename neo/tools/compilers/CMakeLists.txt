
add_definitions(-DDMAP -D__DOOM_DLL__)

# MC_ for MAP COMPILER
set(MC_INCLUDES
	#TypeInfoGen.h
	ToolCancelGuard.h
	)
set(MC_SOURCES
	#TypeInfoGen.cpp
	#main.cpp
	precompiled.cpp
	ToolCancelGuard.cpp
	)

file(GLOB MC_DMAP_INCLUDES dmap/*.h)
file(GLOB MC_DMAP_SOURCES dmap/*.cpp)

if(WIN32)
	list(APPEND MC_SOURCES main.cpp)
else()
	list(APPEND MC_SOURCES main_posix.cpp)
endif()

file(GLOB MC_AAS_INCLUDES ../../aas/*.h)
file(GLOB MC_AAS_SOURCES ../../aas/*.cpp)

file(GLOB MC_AASBUILD_INCLUDES aas/*.h)
file(GLOB MC_AASBUILD_SOURCES aas/*.cpp)

file(GLOB MC_CM_INCLUDES ../../cm/*.h)
file(GLOB MC_CM_SOURCES ../../cm/*.cpp)

set(MC_DECLS_INCLUDES
	../../framework/DeclManager.h
	../../framework/DeclManager_local.h
	../../framework/DeclEntityDef.h
	../../framework/DeclSkin.h
	../../framework/DeclTable.h
	../../d3xp/anim/Anim.h
	../../d3xp/anim/Anim_Blend_local.h
	)
set(MC_DECLS_SOURCES
	../../framework/DeclManager.cpp
	../../framework/DeclManager_decl.cpp
	../../framework/DeclEntityDef.cpp
	../../framework/DeclSkin.cpp
	../../framework/DeclTable.cpp
	../../d3xp/anim/Anim.cpp
	../../d3xp/anim/Anim_Blend.cpp
	../../d3xp/anim/Anim_ModelDef.cpp
	)

set(MC_FRAMEWORK_INCLUDES 
	../../framework/AtomicFileStage.h
	../../framework/BinaryContainer.h
	../../framework/BinaryContainerTools.h
	../../framework/CmdSystem.h
	../../framework/CVarSystem.h
	../../framework/File.h
	../../framework/File_Manifest.h
	../../framework/File_Smf.h
	../../framework/FileSystem.h
	../../framework/FileSystem_local.h
	../../framework/Licensee.h
	../../framework/PositionedIO.h
	../../idlib/precompiled.h
	)
set(MC_FRAMEWORK_SOURCES
	../../framework/AtomicFileStage.cpp
	../../framework/BinaryContainer.cpp
	../../framework/BinaryContainerTools.cpp
	../../framework/CmdSystem.cpp
	../../framework/CVarSystem.cpp
	../../framework/File.cpp
	../../framework/File_Manifest.cpp
	../../framework/File_Smf.cpp
	../../framework/FileSystem.cpp
	../../framework/FileSystem_resources.cpp
	../../framework/FileSystem_open.cpp
	../../framework/PositionedIO.cpp
	)
if(ENABLE_LEGACY_RESOURCES)
	list(APPEND MC_FRAMEWORK_INCLUDES ../../framework/File_Resource.h)
	list(APPEND MC_FRAMEWORK_SOURCES ../../framework/File_Resource.cpp)
endif()

set(MC_RENDERER_INCLUDES 
	../../renderer/BinaryImage.h
	../../renderer/Color/ColorSpace.h
	../../renderer/DestructCooker.h
	../../renderer/Emitter.h
	../../renderer/FxVolume.h
	../../renderer/Image.h
	../../renderer/Material.h
	../../renderer/Material_local.h
	#../../renderer/VertexCache.h
	../../renderer/ModelManager.h
	../../renderer/Model.h
	../../renderer/Model_gltf.h
	../../renderer/Model_gltf_local.h
	../../renderer/Model_ase.h
	../../renderer/Model_lwo.h
	../../renderer/Model_ma.h
	../../renderer/Model_obj.h
	../../renderer/ProcCooker.h
	../../renderer/tr_trisurf_local.h
	)
set(MC_RENDERER_SOURCES
	../../renderer/BinaryImage.cpp
	../../renderer/BinaryImage_M1.cpp
	../../renderer/Color/ColorSpace.cpp
	../../renderer/DestructCooker.cpp
	../../renderer/DXT/DXTEncoder.cpp
	../../renderer/DXT/DXTEncoder_SSE2.cpp
	# TRACK J ( WP-J12c ): the normal maps rbdmap converts are packed as the engine's are ( the bake and its decoder )
	../../renderer/DXT/DXTDecoder.cpp
	../../renderer/NormalVariance.cpp
	# the emitter block's parse, shared with the game ( map.cpp's light parse calls EM_ParseFromDict )
	../../renderer/Emitter.cpp
	../../renderer/GLMatrix.cpp
	../../renderer/ImageManager.cpp
	../../renderer/Image_files.cpp
	#../../renderer/Image_intrinsic.cpp TODO
	../../renderer/Image_load.cpp
	../../renderer/Image_process.cpp
	../../renderer/Image_program.cpp
	../../stub/Image_stub.cpp
	../../renderer/Material.cpp
	../../renderer/Material_stages.cpp
	../../renderer/Material_parse_keywords.cpp
	../../renderer/Material_finalize.cpp
	../../renderer/tr_trisurf.cpp
	../../renderer/tr_trisurf_staging.cpp
	#../../renderer/VertexCache.cpp
	../../renderer/ModelManager.cpp
	../../renderer/ModelManager_import.cpp
	../../renderer/Model.cpp
	../../renderer/Model_convert.cpp
	../../renderer/Model_gltf.cpp
	../../renderer/Model_gltf_import.cpp
	../../renderer/Model_gltf_anim.cpp
	#../../renderer/Model_md5.cpp
	../../renderer/Model_ase.cpp
	../../renderer/Model_lwo.cpp
	../../renderer/Model_ma.cpp
	../../renderer/Model_obj.cpp
	../../renderer/ProcCooker.cpp
	)
	
file(GLOB MC_MIKKTSPACE_INCLUDES ../../libs/mikktspace/*.h)
file(GLOB MC_MIKKTSPACE_SOURCES ../../libs/mikktspace/*.c)

set(MC_CGLTF_INCLUDES ../../libs/cgltf/cgltf.h)
set(MC_CGLTF_SOURCES ../../libs/cgltf/cgltf_impl.c)

set(MC_LZ4_INCLUDES ../../libs/lz4/lz4.h)
set(MC_LZ4_SOURCES ../../libs/lz4/lz4.c)

file(GLOB MC_IMTUI_INCLUDES ../../libs/imtui/*.h)
file(GLOB MC_IMTUI_SOURCES ../../libs/imtui/*.cpp)

# We can't use our well integrated Imgui docking branch because Imtui was developed against an older version
#file(GLOB MC_IMGUI_INCLUDES ../../libs/imgui/*.h)
#file(GLOB MC_IMGUI_SOURCES ../../libs/imgui/*.cpp)

file(GLOB MC_IMGUI_INCLUDES ../../libs/imtui/imgui/*.h)
file(GLOB MC_IMGUI_SOURCES ../../libs/imtui/imgui/*.cpp)

if(MSVC)
	file(GLOB CURSES_INCLUDES ../../libs/imtui/pdcurses/*.h)

	file(GLOB PDCURSES_INCLUDES ../../libs/imtui/pdcurses/pdcurses/*.h)
    file(GLOB PDCURSES_SOURCES ../../libs/imtui/pdcurses/pdcurses/*.c)

    file(GLOB WINCON_INCLUDES ../../libs/imtui/pdcurses/wincon/*.h)
    file(GLOB WINCON_SOURCES ../../libs/imtui/pdcurses/wincon/*.c)

    add_library(imtui-pdcurses STATIC
        ${CURSES_INCLUDES}
		${PDCURSES_INCLUDES}
        ${PDCURSES_SOURCES}
        ${WINCON_INCLUDES}
        ${WINCON_SOURCES}
        )

	target_include_directories(imtui-pdcurses PRIVATE
       ../../libs/imtui/pdcurses
       )

	set_target_properties(imtui-pdcurses PROPERTIES LINKER_LANGUAGE C)
    target_link_libraries(imtui-pdcurses PUBLIC
        winmm
        )
else()
	find_package(Curses REQUIRED)
        CHECK_LIBRARY_EXISTS("${CURSES_NCURSES_LIBRARY}"
            nodelay "" CURSES_NCURSES_HAS_NODELAY)
        if(NOT CURSES_NCURSES_HAS_NODELAY)
            find_library(CURSES_EXTRA_LIBRARY tinfo)
            CHECK_LIBRARY_EXISTS("${CURSES_EXTRA_LIBRARY}"
                nodelay "" CURSES_TINFO_HAS_NODELAY)
        endif()
        if(CURSES_EXTRA_LIBRARY)
            set(CURSES_LIBRARIES ${CURSES_LIBRARIES} ${CURSES_EXTRA_LIBRARY})
        endif()
endif()

set(MC_INCLUDES_ALL
			${MC_INCLUDES}
			${MC_FRAMEWORK_INCLUDES}
			${MC_RENDERER_INCLUDES}
			${MC_DMAP_INCLUDES}
			${MC_AAS_INCLUDES}
			${MC_AASBUILD_INCLUDES}
			${MC_CM_INCLUDES}
			${MC_MIKKTSPACE_INCLUDES}
			${MC_CGLTF_INCLUDES}
			${MC_LZ4_INCLUDES}
			${MC_DECLS_INCLUDES}
			${MC_IMGUI_INCLUDES}
			${MC_IMTUI_INCLUDES}
			)
			
set(MC_SOURCES_ALL
			${MC_SOURCES}
			${MC_FRAMEWORK_SOURCES}
			${MC_RENDERER_SOURCES}
			${MC_DMAP_SOURCES}
			${MC_AAS_SOURCES}
			${MC_AASBUILD_SOURCES}
			${MC_CM_SOURCES}
			${MC_MIKKTSPACE_SOURCES}
			${MC_CGLTF_SOURCES}
			${MC_LZ4_SOURCES}
			${MC_DECLS_SOURCES}
			${MC_IMGUI_SOURCES}
			${MC_IMTUI_SOURCES}
			)

source_group("main" FILES ${MC_INCLUDES})
source_group("main" FILES ${MC_SOURCES})
source_group("dmap" FILES ${MC_DMAP_INCLUDES})
source_group("dmap" FILES ${MC_DMAP_SOURCES})
source_group("engine\\framework" FILES ${MC_FRAMEWORK_INCLUDES})
source_group("engine\\framework" FILES ${MC_FRAMEWORK_SOURCES})
source_group("engine\\renderer" FILES ${MC_RENDERER_INCLUDES})
source_group("engine\\renderer" FILES ${MC_RENDERER_SOURCES})
source_group("engine\\aas" FILES ${MC_AAS_INCLUDES})
source_group("engine\\aas" FILES ${MC_AAS_SOURCES})
source_group("aasbuild" FILES ${MC_AASBUILD_INCLUDES})
source_group("aasbuild" FILES ${MC_AASBUILD_SOURCES})
source_group("engine\\cm" FILES ${MC_CM_INCLUDES})
source_group("engine\\cm" FILES ${MC_CM_SOURCES})

source_group("libs\\mikktspace" FILES ${MC_MIKKTSPACE_INCLUDES})
source_group("libs\\mikktspace" FILES ${MC_MIKKTSPACE_SOURCES})
source_group("libs\\cgltf" FILES ${MC_CGLTF_INCLUDES})
source_group("libs\\cgltf" FILES ${MC_CGLTF_SOURCES})
source_group("libs\\lz4" FILES ${MC_LZ4_INCLUDES})
source_group("libs\\lz4" FILES ${MC_LZ4_SOURCES})
source_group("libs\\imtui" FILES ${MC_IMTUI_INCLUDES})
source_group("libs\\imtui" FILES ${MC_IMTUI_SOURCES})
source_group("libs\\imtui\\imgui" FILES ${MC_IMGUI_INCLUDES})
source_group("libs\\imtui\\imgui" FILES ${MC_IMGUI_SOURCES})

source_group("decls" FILES ${MC_DECLS_INCLUDES})
source_group("decls" FILES ${MC_DECLS_SOURCES})

set(MC_PRECOMPILED_SOURCES ${MC_SOURCES_ALL})
list(REMOVE_ITEM MC_PRECOMPILED_SOURCES ${MC_MIKKTSPACE_SOURCES} ${MC_CGLTF_SOURCES} ${MC_LZ4_SOURCES} ${MC_IMGUI_SOURCES} ${MC_IMTUI_SOURCES})
# puncho - join 91: DXTDecoder.cpp does not include precompiled.h (matches neo/CMakeLists.txt; avoids MSVC C1010)
list(REMOVE_ITEM MC_PRECOMPILED_SOURCES ../../renderer/DXT/DXTDecoder.cpp)

include_directories(
	.
	../../idlib
	../../libs/
	../../libs/cgltf
	../../libs/lz4
	)

if(MSVC)

	list(REMOVE_ITEM MC_PRECOMPILED_SOURCES precompiled.cpp) 

	#foreach( src_file ${MC_PRECOMPILED_SOURCES} )
	#	message(STATUS "-include precompiled.h for ${src_file}")
	#endforeach()

    #set_target_properties(idlib PROPERTIES COMPILE_FLAGS "/Yuprecompiled.h")
    set_source_files_properties(precompiled.cpp
        PROPERTIES
        COMPILE_FLAGS "/Ycprecompiled.h"
        OBJECT_OUTPUTS "precompiled.pch"
        )
		
	set_source_files_properties(
		${MC_PRECOMPILED_SOURCES}
		PROPERTIES
		COMPILE_FLAGS "/Yuprecompiled.h"
		OBJECT_DEPENDS "precompiled.pch"
		)

	# SRS - disable certain MSVC warnings for select third-party source libraries, consider updating versions in the future?
	# C4005: macro redefinition, C4244: type conversion with possible loss of data, C4305: trucation from double to float
	set_source_files_properties(
			${MC_IMTUI_SOURCES} ${MC_IMGUI_SOURCES}
			PROPERTIES
			COMPILE_FLAGS "/wd4005 /wd4244 /wd4305"
			)

	# C4244, C4267: type conversion with possible loss of data, C4996: declared deprecated
	set_source_files_properties(
			${PDCURSES_SOURCES} ${WINCON_SOURCES}
			PROPERTIES
			COMPILE_FLAGS "/wd4244 /wd4267 /wd4996"
			)
	set_source_files_properties(
			${MC_CGLTF_SOURCES}
			${MC_LZ4_SOURCES}
			PROPERTIES
			COMPILE_FLAGS "/W0"
			)

    add_executable(rbdmap ${MC_SOURCES_ALL} ${MC_INCLUDES_ALL})
	add_dependencies(rbdmap idlib  ${ISPC_TEXCOMP_LIBRARY})
	target_link_libraries(rbdmap idlib winmm imtui-pdcurses Shlwapi ${ISPC_TEXCOMP_LIBRARY})
	# the same stack as the game ( see the game target in ../../CMakeLists.txt ): the compiler is the game's own code,
	# written for a 16 MB reserve, and its tree builders recurse by the depth of the map
	set_property(TARGET rbdmap APPEND_STRING PROPERTY LINK_FLAGS " /STACK:16777216,65536")

	# set MSVC default debug directory on executable	
	if(CMAKE_MAJOR_VERSION EQUAL 3 AND CMAKE_MINOR_VERSION GREATER_EQUAL 8)
		set_target_properties(rbdmap PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/..")
	endif()
	
else()
	include_directories(.)

	# SRS - disable certain gcc/clang warnings for select third-party source libraries, consider updating versions in the future?
	set_source_files_properties(
			${MC_CGLTF_SOURCES}
			${MC_LZ4_SOURCES}
			PROPERTIES
			COMPILE_FLAGS "-w"
			)

	add_executable(rbdmap ${MC_SOURCES_ALL} ${MC_INCLUDES_ALL})
	add_dependencies(rbdmap idlib ${ISPC_TEXCOMP_LIBRARY})

	if(USE_PRECOMPILED_HEADERS)
		target_precompile_headers(rbdmap PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_CURRENT_SOURCE_DIR}/precompiled.h>")
		set_source_files_properties(
			${MC_MIKKTSPACE_SOURCES} ${MC_CGLTF_SOURCES} ${MC_LZ4_SOURCES}
			${MC_IMGUI_SOURCES} ${MC_IMTUI_SOURCES}
			../../renderer/DXT/DXTDecoder.cpp
			PROPERTIES SKIP_PRECOMPILE_HEADERS ON
		)
	endif()

	target_link_libraries(rbdmap idlib ${CURSES_NCURSES_LIBRARY} ${ISPC_TEXCOMP_LIBRARY})
endif()
	

