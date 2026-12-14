# neo/libs/ispc_texcomp/CMakeLists.txt

cmake_minimum_required(VERSION 3.10)

# Name of the library
set(LIB_NAME ispc_texcomp)

# Find the ISPC compiler
if (MSVC)
    find_program(ISPC_EXECUTABLE 
    NAMES ispc ispc.exe
    PATHS ${CMAKE_SOURCE_DIR}/../tools/ispc/bin
    NO_DEFAULT_PATH)

    if (NOT ISPC_EXECUTABLE)
        find_program(ISPC_EXECUTABLE ispc)
    endif()
    
    message(STATUS "Setting 'ISPC_EXECUTABLE' to '${ISPC_EXECUTABLE}'")
else()
    find_program(ISPC_EXECUTABLE ispc)
endif()

if(NOT ISPC_EXECUTABLE)
    message(FATAL_ERROR "ISPC compiler not found. Please install ISPC and ensure it is in the PATH.")
endif()

# Source files
set(SOURCES
    ispc_texcomp.h
    ispc_texcomp.cpp
)

# ISPC file
set(ISPC_SOURCE kernel.ispc)
set(ISPC_HEADER ${CMAKE_CURRENT_BINARY_DIR}/kernel_ispc.h)

if (MSVC)
    set(ISPC_OBJ_EXT obj)
else()
    set(ISPC_OBJ_EXT o)
    set(ISPC_PIC --pic)
endif()

# ISPC compilation command
# Target for x86_64
if (USE_INTRINSICS_SSE)
    # multi-target build: ISPC emits a dispatch object ( kernel.o ) that selects the AVX2 or SSE4 variant at runtime,
    # plus one object and one header per target ( kernel_<target>.o, kernel_ispc_<target>.h )
    # --opt=disable-fma: no fused multiply-add in the AVX2 variant, so its float math rounds like the SSE4 variant's
    set(ISPC_OBJ_BASE ${CMAKE_CURRENT_BINARY_DIR}/kernel.${ISPC_OBJ_EXT})
    set(ISPC_OBJS
        ${ISPC_OBJ_BASE}
        ${CMAKE_CURRENT_BINARY_DIR}/kernel_sse4.${ISPC_OBJ_EXT}
        ${CMAKE_CURRENT_BINARY_DIR}/kernel_avx2.${ISPC_OBJ_EXT}
    )
    set(ISPC_HEADERS
        ${ISPC_HEADER}
        ${CMAKE_CURRENT_BINARY_DIR}/kernel_ispc_sse4.h
        ${CMAKE_CURRENT_BINARY_DIR}/kernel_ispc_avx2.h
    )
    add_custom_command(
        OUTPUT ${ISPC_OBJS} ${ISPC_HEADERS}
        COMMAND ${ISPC_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/${ISPC_SOURCE}
                -o ${ISPC_OBJ_BASE}
                -h ${ISPC_HEADER}
                --target=sse4-i32x4,avx2-i32x8 --arch=x86-64 --opt=disable-fma ${ISPC_PIC}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${ISPC_SOURCE}
        COMMENT "Compiling ISPC file ${ISPC_SOURCE} ( sse4-i32x4, avx2-i32x8 )"
    )
# Target for arm64
elseif (USE_INTRINSICS_NEON)
    set(ISPC_OBJS ${CMAKE_CURRENT_BINARY_DIR}/kernel.${ISPC_OBJ_EXT})
    set(ISPC_HEADERS ${ISPC_HEADER})
    add_custom_command(
        OUTPUT ${ISPC_OBJS} ${ISPC_HEADERS}
        COMMAND ${ISPC_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/${ISPC_SOURCE}
                -o ${ISPC_OBJS}
                -h ${ISPC_HEADER}
                --target=neon-i32x8 --arch=aarch64 ${ISPC_PIC}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${ISPC_SOURCE}
        COMMENT "Compiling ISPC file ${ISPC_SOURCE}"
    )
else()
    message(FATAL_ERROR "ISPC compilation not implemented for non-x86_64 and non-arm64 platforms.")
endif()

set_source_files_properties(${ISPC_OBJS} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

# Create a static library
add_library(${LIB_NAME} STATIC
    ${SOURCES}
    ${ISPC_OBJS}
)

# Include directories
target_include_directories(${LIB_NAME} PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_BINARY_DIR} # For kernel.h
)

# Ensure ISPC objects are created before the library
add_dependencies(${LIB_NAME} ${LIB_NAME}_ispc)

# Custom target to enforce dependency
add_custom_target(${LIB_NAME}_ispc
    DEPENDS ${ISPC_OBJS} ${ISPC_HEADERS}
)

# Platform-specific settings (if needed)
if(MSVC)
    target_compile_options(${LIB_NAME} PRIVATE /W4)
else()
    target_compile_options(${LIB_NAME} PRIVATE -Wall -Wextra)
endif()

