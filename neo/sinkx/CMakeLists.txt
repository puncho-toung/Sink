include( ${CMAKE_CURRENT_SOURCE_DIR}/sinkx_flags.cmake )

set( SINKX_PUBLIC_HEADERS
	SinkX_types.h
	SinkX_records.h
	SinkX.h
)

set( SINKX_PRIVATE_HEADERS
	SinkX_det.h
	SinkX_body.h
	SinkX_hull.h
	SinkX_gjk.h
	SinkX_broad.h
	SinkX_island.h
	SinkX_island_local.h
	SinkX_manifold.h
	SinkX_manifold_local.h
	SinkX_mtd.h
	SinkX_mtd_local.h
	SinkX_lcp.h
)

set( SINKX_SOURCES
	SinkX_det.cpp
	SinkX_body.cpp
	SinkX_hull.cpp
	SinkX_gjk.cpp
	SinkX_broad.cpp
	SinkX_island.cpp
	SinkX_island_rebuild.cpp
	SinkX_manifold.cpp
	SinkX_manifold_clip.cpp
	SinkX_manifold_box.cpp
	SinkX_mtd.cpp
	SinkX_mtd_topo.cpp
	SinkX_lcp.cpp
)

add_library( sinkx STATIC
	${SINKX_PUBLIC_HEADERS}
	${SINKX_PRIVATE_HEADERS}
	${SINKX_SOURCES}
)

# Strictly order compilation after idlib so idlib's PCH cleanup cannot race with SinkX TUs.
add_dependencies( sinkx idlib )

target_include_directories( sinkx
	PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}
		${CMAKE_SOURCE_DIR}/idlib
		${CMAKE_SOURCE_DIR}
)

target_link_libraries( sinkx
	PRIVATE
		sinkx_fp
)
