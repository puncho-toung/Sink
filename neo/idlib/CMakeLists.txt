
add_definitions(-D__IDLIB__ -D__DOOM_DLL__)

file(GLOB ID__INCLUDES *.h)
file(GLOB ID__SOURCES *.cpp)
file(GLOB ID_BV_INCLUDES bv/*.h)
file(GLOB ID_BV_SOURCES bv/*.cpp)
file(GLOB ID_CONTAINERS_INCLUDES containers/*.h)
file(GLOB ID_CONTAINERS_SOURCES containers/*.cpp)
file(GLOB ID_GEOMETRY_INCLUDES geometry/*.h)
file(GLOB ID_GEOMETRY_SOURCES geometry/*.cpp)
file(GLOB ID_HASHING_INCLUDES hashing/*.h)
file(GLOB ID_HASHING_SOURCES hashing/*.cpp)
file(GLOB ID_MATH_INCLUDES math/*.h)
file(GLOB ID_MATH_SOURCES math/*.cpp)
file(GLOB ID_SYS_INCLUDES sys/*.h)
file(GLOB ID_SYS_SOURCES sys/*.cpp)

if(MSVC)
	file(GLOB ID_SYS_WIN32_INCLUDES sys/win32/*.h)
	file(GLOB ID_SYS_WIN32_SOURCES sys/win32/*.cpp)
else()
	file(GLOB ID_SYS_POSIX_INCLUDES sys/posix/*.h)
	file(GLOB ID_SYS_POSIX_SOURCES sys/posix/*.cpp)
endif()

set(ID_INCLUDES_ALL
		${ID__INCLUDES}
		${ID_BV_INCLUDES}
		${ID_CONTAINERS_INCLUDES}
		${ID_GEOMETRY_INCLUDES}
		${ID_HASHING_INCLUDES}
		${ID_MATH_INCLUDES}
		${ID_SYS_INCLUDES}
		)
			
set(ID_SOURCES_ALL
		${ID__SOURCES}
		${ID_BV_SOURCES}
		${ID_CONTAINERS_SOURCES}
		${ID_GEOMETRY_SOURCES}
		${ID_HASHING_SOURCES}
		${ID_MATH_SOURCES}
		${ID_SYS_SOURCES}
		)
			
if(MSVC)
	list(APPEND ID_INCLUDES_ALL ${ID_SYS_WIN32_INCLUDES})
	list(APPEND ID_SOURCES_ALL ${ID_SYS_WIN32_SOURCES})
else()
	list(APPEND ID_INCLUDES_ALL ${ID_SYS_POSIX_INCLUDES})
	list(APPEND ID_SOURCES_ALL ${ID_SYS_POSIX_SOURCES})
endif()

source_group("" FILES ${ID__INCLUDES})
source_group("" FILES ${ID__SOURCES})
source_group("bv" FILES ${ID_BV_INCLUDES})
source_group("bv" FILES ${ID_BV_SOURCES})
source_group("containers" FILES ${ID_CONTAINERS_INCLUDES})
source_group("containers" FILES ${ID_CONTAINERS_SOURCES})
source_group("geometry" FILES ${ID_GEOMETRY_INCLUDES})
source_group("geometry" FILES ${ID_GEOMETRY_SOURCES})
source_group("hashing" FILES ${ID_HASHING_INCLUDES})
source_group("hashing" FILES ${ID_HASHING_SOURCES})
source_group("math" FILES ${ID_MATH_INCLUDES})
source_group("math" FILES ${ID_MATH_SOURCES})
source_group("sys" FILES ${ID_SYS_INCLUDES})
source_group("sys" FILES ${ID_SYS_SOURCES})

if(MSVC)
	source_group("sys\\win32" FILES ${ID_SYS_WIN32_INCLUDES})
	source_group("sys\\win32" FILES ${ID_SYS_WIN32_SOURCES})
else()
	source_group("sys\\posix" FILES ${ID_SYS_POSIX_INCLUDES})
	source_group("sys\\posix" FILES ${ID_SYS_POSIX_SOURCES})
endif()

#if(STANDALONE)
#	add_definitions(-DSTANDALONE)
#endif()

set(ID_PRECOMPILED_SOURCES ${ID_SOURCES_ALL})
list(REMOVE_ITEM ID_PRECOMPILED_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/geometry/RenderMatrix.cpp)
list(REMOVE_ITEM ID_PRECOMPILED_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/SoftwareCache.cpp)
# Contract 9.3: exclude Simd_AVX2_Kernels.cpp from PCH in both MSVC and GCC/Clang branches
list(REMOVE_ITEM ID_PRECOMPILED_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/math/Simd_AVX2_Kernels.cpp)

if(USE_INTRINSICS_SSE AND (CMAKE_SYSTEM_PROCESSOR MATCHES "(x86)|(X86)|(amd64)|(AMD64)|(i[3-6]86)" OR CMAKE_OSX_ARCHITECTURES MATCHES "x86_64"))
	if(MSVC)
		set_source_files_properties(
			${CMAKE_CURRENT_SOURCE_DIR}/math/Simd_AVX2_Kernels.cpp
			PROPERTIES
			COMPILE_OPTIONS "/arch:AVX2;/fp:precise"
			)
	elseif(CMAKE_COMPILER_IS_GNUCC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
		set_source_files_properties(
			${CMAKE_CURRENT_SOURCE_DIR}/math/Simd_AVX2_Kernels.cpp
			PROPERTIES
			COMPILE_OPTIONS "-mavx2;-mno-fma;-ffp-contract=off"
			)
	endif()
endif()

# WP-SL2: Ensure MapShare.cpp is explicitly listed and never contracts FMA (even in Debug builds).
list(FIND ID_SOURCES_ALL "${CMAKE_CURRENT_SOURCE_DIR}/MapShare.cpp" _mapshare_idx)
if(_mapshare_idx EQUAL -1)
	list(APPEND ID_SOURCES_ALL "${CMAKE_CURRENT_SOURCE_DIR}/MapShare.cpp")
endif()
if(CMAKE_COMPILER_IS_GNUCC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
	set_source_files_properties(
		${CMAKE_CURRENT_SOURCE_DIR}/MapShare.cpp
		PROPERTIES
		COMPILE_OPTIONS "-ffp-contract=off"
		)
endif()

if(MSVC)
    list(REMOVE_ITEM ID_PRECOMPILED_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/precompiled.cpp)

    #set_target_properties(idlib PROPERTIES COMPILE_FLAGS "/Yuprecompiled.h")
    set_source_files_properties(precompiled.cpp
        PROPERTIES
        COMPILE_FLAGS "/Ycprecompiled.h"
        OBJECT_OUTPUTS "precompiled.pch"
        )
        set_source_files_properties(
            ${ID_PRECOMPILED_SOURCES}
            PROPERTIES
            COMPILE_FLAGS "/Yuprecompiled.h"
            OBJECT_DEPENDS "precompiled.pch"
            )

    add_library(idlib ${ID_SOURCES_ALL} ${ID_INCLUDES_ALL})
else()

	include_directories(.)

	add_library(idlib ${ID_SOURCES_ALL} ${ID_INCLUDES_ALL})

	if(USE_PRECOMPILED_HEADERS)
		target_precompile_headers(idlib PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_CURRENT_SOURCE_DIR}/precompiled.h>")
		set_source_files_properties(
			"${CMAKE_CURRENT_SOURCE_DIR}/geometry/RenderMatrix.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/SoftwareCache.cpp"
			"${CMAKE_CURRENT_SOURCE_DIR}/math/Simd_AVX2_Kernels.cpp"
			PROPERTIES SKIP_PRECOMPILE_HEADERS ON
		)
	endif()
	
endif()
	
if(OPTICK)
	target_compile_definitions(idlib PUBLIC USE_OPTICK=1)
else()
	target_compile_definitions(idlib PUBLIC USE_OPTICK=0)
endif()

# if(MSVC)
	# # set_source_files_properties(precompiled.cpp
        # # PROPERTIES
        # # COMPILE_FLAGS "/Ycprecompiled.h"
        # # )
		
	# #set_target_properties(idlib PROPERTIES COMPILE_FLAGS "/Yuprecompiled.h")
# endif()
