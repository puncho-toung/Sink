include(../compileshaders.cmake)

file(GLOB globalshaders "BRDF.inc.hlsl" "caustics.inc.hlsl" "dual_layer.inc.hlsl" "flowmap.inc.hlsl" "global_inc.hlsl" "vulkan.hlsli" "emitter.inc.hlsl" "froxel_fog.inc.hlsl" "lightfroxel.inc.hlsl" "lightlists.inc.hlsl" "lightrecord.inc.hlsl" "lightrecord_core.inc.hlsl" "material_slots.inc.hlsl" "ppr_common.inc.hlsl" "slot_rmaod.inc.hlsl" "softparticle.inc.hlsl" "sss_transmission.inc.hlsl" "vogel.inc.hlsl" "wind_sway.inc.hlsl" "world_splat.inc.hlsl" "wound_cutout.inc.hlsl" "builtin/media/steerable_noise.inc.hlsl" "renderParmSet0.inc.hlsl" "renderParmSet1.inc.hlsl" "renderParmSet2.inc.hlsl" "renderParmSet3.inc.hlsl" "renderParmSet4.inc.hlsl" "renderParmSet5.inc.hlsl" "renderParmSet6.inc.hlsl" "renderParmSet7.inc.hlsl" "renderParmSet8.inc.hlsl" "renderParmSet9.inc.hlsl" "renderParmSet10.inc.hlsl" "renderParmSet11.inc.hlsl" "renderParmSet12.inc.hlsl" "renderParmSet13.inc.hlsl" "renderParmSet14.inc.hlsl")
file(GLOB builtins "builtin/*.hlsl")
file(GLOB cloth "builtin/cloth/*hlsl")
file(GLOB debug "builtin/debug/*hlsl")
file(GLOB dual "builtin/dual/*hlsl")
file(GLOB fog "builtin/fog/*hlsl")
file(GLOB legacy "builtin/legacy/*hlsl")
file(GLOB lighting "builtin/lighting/*hlsl")
file(GLOB media "builtin/media/*hlsl")
file(GLOB oit "builtin/oit/*hlsl")
file(GLOB post "builtin/post/*hlsl")
file(GLOB ppr "builtin/ppr/*hlsl")
file(GLOB ssao "builtin/SSAO/*hlsl")
file(GLOB ssgi "builtin/SSGI/*hlsl")
file(GLOB video "builtin/video/*hlsl")
file(GLOB volumetrics "builtin/volumetrics/*hlsl")
file(GLOB vr "builtin/VR/*hlsl")
file(GLOB usershaders "*.hlsl")

list(REMOVE_ITEM usershaders ${globalshaders})

set(shaders ${globalshaders} ${builtins} ${cloth} ${debug} ${dual} ${fog} ${legacy} ${lighting} ${media} ${oit} ${post} ${ppr} ${ssao} ${ssgi} ${video} ${volumetrics} ${vr} ${usershaders})

source_group("builtin" FILES ${builtins})
source_group("builtin/cloth" FILES ${cloth})
source_group("builtin/debug" FILES ${debug})
source_group("builtin/dual" FILES ${dual})
source_group("builtin/fog" FILES ${fog})
source_group("builtin/legacy" FILES ${legacy})
source_group("builtin/lighting" FILES ${lighting})
source_group("builtin/media" FILES ${media})
source_group("builtin/oit" FILES ${oit})
source_group("builtin/post" FILES ${post})
source_group("builtin/ppr" FILES ${ppr})
source_group("builtin/SSAO" FILES ${ssao})
source_group("builtin/SSGI" FILES ${ssgi})
source_group("builtin/video" FILES ${video})
source_group("builtin/volumetrics" FILES ${volumetrics})
source_group("builtin/VR" FILES ${vr})
source_group("global" FILES ${globalshaders})

source_group("user" FILES ${usershaders})

if(STANDALONE)
    compile_shaders_all_platforms(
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

# ---- TRACK J ( WP-J33 ) ----
# the light-grid ray bake's programs: a second ShaderMake run with a config of their own ( bake.cfg ), SPIR-V only, at
# shader model 6.0 with the engine's SPIR-V flags ( compile_shaders' defaults ). shaders.cfg is compiled for every API and
# would fail on RayQuery in DXIL and DXBC; ShaderMake's shader model is per run, not per line
file(GLOB bakeshaders "builtin/bake/*hlsl")
source_group("builtin/bake" FILES ${bakeshaders})
if (REVERSED_Z)
    set(BAKE_DEPTH_SUFFIX _rz)
else()
    set(BAKE_DEPTH_SUFFIX "")
endif()
if(STANDALONE)
    set(BAKE_OUTPUT_BASE ${CMAKE_CURRENT_SOURCE_DIR}/../../content/renderprogs2)
else()
    set(BAKE_OUTPUT_BASE ${CMAKE_CURRENT_SOURCE_DIR}/../../base/renderprogs2)
endif()
# merge review G1: without Vulkan there is no SPIR-V compiler and nothing to run them, so no empty targets stand in for them
if(USE_VULKAN)
compile_shaders(
    TARGET ShadersBake
    CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/bake.cfg
    SPIRV_DXC ${BAKE_OUTPUT_BASE}/spirv${BAKE_DEPTH_SUFFIX}
    SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    SOURCES ${bakeshaders} ${CMAKE_CURRENT_SOURCE_DIR}/bake.cfg
)
add_dependencies(ShadersBake ShaderMake)
add_dependencies(Shaders ShadersBake)
endif()
# ---- END TRACK J ----

# ---- WP-RTSSR: hybrid SSR + ray-query fallback compute shaders (SPIR-V only, SM 6.0) ----
file(GLOB rtshaders "builtin/rt/*hlsl")
source_group("builtin/rt" FILES ${rtshaders})
if(USE_VULKAN)
compile_shaders(
    TARGET ShadersRT
    CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/rt.cfg
    SPIRV_DXC ${BAKE_OUTPUT_BASE}/spirv${BAKE_DEPTH_SUFFIX}
    SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    SOURCES ${rtshaders} ${CMAKE_CURRENT_SOURCE_DIR}/rt.cfg
)
add_dependencies(ShadersRT ShaderMake)
add_dependencies(Shaders ShadersRT)
endif()
# ---- END WP-RTSSR ----

# TRACK M ( WP-M1a ): development blobs, never loaded by the game ( the layer core's GPU test ): shaders_dev.cfg into
# base/renderprogs2/dev/<api>, so that kept builds carry them and shipping can leave the folder out. shaders.cfg is untouched.
file(GLOB media "builtin/media/*hlsl")
source_group("builtin/media" FILES ${media})
if(STANDALONE)
    set(DEV_SHADER_OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/../../content/renderprogs2/dev)
else()
    set(DEV_SHADER_OUTPUT ${CMAKE_CURRENT_SOURCE_DIR}/../../base/renderprogs2/dev)
endif()
compile_shaders_all_platforms(
    TARGET ShadersDev
    CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/shaders_dev.cfg
    OUTPUT_BASE ${DEV_SHADER_OUTPUT}
    SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    SOURCES ${media}
)
add_dependencies(Shaders ShadersDev)
# TRACK M end
