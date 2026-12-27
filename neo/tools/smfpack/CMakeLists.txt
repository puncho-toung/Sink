# Standalone pure-C++17 SMF1 outer pack archive library (smfpack_lib) and CLI tool (smfpack)

set(SMFPACK_LIB_INCLUDES
	SmfPackIO.h
	SmfIngest.h
	SmfWriter.h
	SmfVerify.h
)

set(SMFPACK_LIB_SOURCES
	SmfPackIO.cpp
	SmfIngest.cpp
	SmfWriter.cpp
	SmfVerify.cpp
)

add_library(smfpack_lib STATIC
	${SMFPACK_LIB_INCLUDES}
	${SMFPACK_LIB_SOURCES}
)

set_target_properties(smfpack_lib PROPERTIES
	CXX_STANDARD 17
	CXX_STANDARD_REQUIRED ON
	CXX_EXTENSIONS OFF
)

target_include_directories(smfpack_lib
	PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}
	PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/../../idlib/containers
		${CMAKE_CURRENT_SOURCE_DIR}/../../idlib/hashing
		${CMAKE_CURRENT_SOURCE_DIR}/../../libs/lz4
)

if(ZLIB_FOUND)
	target_include_directories(smfpack_lib PRIVATE ${ZLIB_INCLUDE_DIRS})
	target_link_libraries(smfpack_lib PUBLIC ${ZLIB_LIBRARY})
else()
	target_include_directories(smfpack_lib PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/zlib)
endif()

if(NOT MSVC)
	target_compile_options(smfpack_lib PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wno-unused-parameter>)
endif()

if(UNIX)
	find_package(Threads REQUIRED)
	target_link_libraries(smfpack_lib PUBLIC Threads::Threads)
endif()

if(WIN32)
	target_compile_definitions(smfpack_lib PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

if(NOT DEFINED BUILD_SMFPACK OR BUILD_SMFPACK)
	set(SMFPACK_CLI_INCLUDES
		SmfSelfTest.h
	)

	set(SMFPACK_CLI_SOURCES
		SmfSelfTest.cpp
		main.cpp
	)

	set(SMFPACK_THIRDPARTY_SOURCES
		${CMAKE_CURRENT_SOURCE_DIR}/../../libs/lz4/lz4.c
		${CMAKE_CURRENT_SOURCE_DIR}/../../libs/lz4/lz4hc.c
	)

	if(NOT ZLIB_FOUND)
		file(GLOB SMFPACK_ZLIB_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/zlib/*.c)
		# neo/libs/zlib/trees.c includes idlib/sys/sys_defines.h unless DMAP is defined; keep smfpack 100% idlib-free
		set_source_files_properties(${SMFPACK_ZLIB_SOURCES} PROPERTIES COMPILE_DEFINITIONS "DMAP")
		list(APPEND SMFPACK_THIRDPARTY_SOURCES ${SMFPACK_ZLIB_SOURCES})
	endif()

	add_executable(smfpack
		${SMFPACK_CLI_INCLUDES}
		${SMFPACK_CLI_SOURCES}
		${SMFPACK_THIRDPARTY_SOURCES}
	)

	set_target_properties(smfpack PROPERTIES
		CXX_STANDARD 17
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
	)

	target_include_directories(smfpack PRIVATE
		.
		${CMAKE_CURRENT_SOURCE_DIR}/../../idlib/containers
		${CMAKE_CURRENT_SOURCE_DIR}/../../idlib/hashing
		${CMAKE_CURRENT_SOURCE_DIR}/../../libs/lz4
	)

	if(ZLIB_FOUND)
		target_include_directories(smfpack PRIVATE ${ZLIB_INCLUDE_DIRS})
	else()
		target_include_directories(smfpack PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/zlib)
	endif()

	if(MSVC)
		set_source_files_properties(
			${SMFPACK_THIRDPARTY_SOURCES}
			PROPERTIES COMPILE_FLAGS "/W0 /D_CRT_SECURE_NO_WARNINGS"
		)
	else()
		set_source_files_properties(
			${SMFPACK_THIRDPARTY_SOURCES}
			PROPERTIES COMPILE_FLAGS "-w"
		)
		target_compile_options(smfpack PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wno-unused-parameter>)
	endif()

	target_link_libraries(smfpack PRIVATE smfpack_lib)

	if(WIN32)
		target_compile_definitions(smfpack PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
	endif()
endif()
