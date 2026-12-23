# Standalone command-line asset converter and bipartite animation combiner for RBDOOM-3-BFG (rbgltfconv)

set(GLTFCONV_INCLUDES
	ConvTypes.h
	ConvVfs.h
	LoadDoomBinary.h
	LoadDoomLegacy.h
	LoadObjFbx.h
	GltfWriter.h
	DefGraph.h
	Verifier.h
)

set(GLTFCONV_SOURCES
	ConvVfs.cpp
	LoadDoomBinary.cpp
	LoadDoomLegacy.cpp
	LoadObjFbx.cpp
	GltfWriter.cpp
	DefGraph.cpp
	Verifier.cpp
	main.cpp
)

set(GLTFCONV_THIRDPARTY_SOURCES
	cgltf_write_impl.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../libs/cgltf/cgltf_impl.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../libs/lz4/lz4.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../libs/ufbx/ufbx.c
	${CMAKE_CURRENT_SOURCE_DIR}/../../libs/mikktspace/mikktspace.c
)

if(NOT ZLIB_FOUND)
	file(GLOB GLTFCONV_ZLIB_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/zlib/*.c)
	list(APPEND GLTFCONV_THIRDPARTY_SOURCES ${GLTFCONV_ZLIB_SOURCES})
endif()

add_executable(rbgltfconv
	${GLTFCONV_INCLUDES}
	${GLTFCONV_SOURCES}
	${GLTFCONV_THIRDPARTY_SOURCES}
)

target_include_directories(rbgltfconv PRIVATE
	.
	${CMAKE_CURRENT_SOURCE_DIR}/../..
	${CMAKE_CURRENT_SOURCE_DIR}/../../libs/cgltf
	${CMAKE_CURRENT_SOURCE_DIR}/../../libs/lz4
	${CMAKE_CURRENT_SOURCE_DIR}/../../libs/ufbx
	${CMAKE_CURRENT_SOURCE_DIR}/../../libs/mikktspace
)

if(ZLIB_FOUND)
	target_include_directories(rbgltfconv PRIVATE ${ZLIB_INCLUDE_DIRS})
else()
	target_include_directories(rbgltfconv PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/zlib)
endif()

if(MSVC)
	set_source_files_properties(
		${GLTFCONV_THIRDPARTY_SOURCES}
		PROPERTIES COMPILE_FLAGS "/W0 /D_CRT_SECURE_NO_WARNINGS"
	)
else()
	set_source_files_properties(
		${GLTFCONV_THIRDPARTY_SOURCES}
		PROPERTIES COMPILE_FLAGS "-w"
	)
	target_compile_options(rbgltfconv PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

if(ZLIB_FOUND)
	target_link_libraries(rbgltfconv PRIVATE ${ZLIB_LIBRARY})
endif()

if(UNIX)
	find_package(Threads REQUIRED)
	target_link_libraries(rbgltfconv PRIVATE Threads::Threads ${CMAKE_DL_LIBS} m)
endif()

if(WIN32)
	target_compile_definitions(rbgltfconv PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
