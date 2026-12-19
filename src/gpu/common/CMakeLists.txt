# Vulkan-free shared layer of the GPU renderers (brimir-gpu-common): the API-neutral logic any GPU renderer reuses,
# starting with the output policies (output_policy.*: output size, crop guard, rotation, output image retry backoff,
# scale restore schedule), the VDP1 CPU shadow with its readback bookkeeping (vdp1_shadow.*), the VDP1 statistics lines
# of an output's detach (vdp1_sync_summary.*) and the API-neutral VDP renderer whose back-half hooks a graphics API
# implements (gpu_vdp_renderer_core.*). Nothing here includes a Vulkan header. Added regardless of BRIMIR_VULKAN, so
# its [gpu-common] tests also run in BRIMIR_VULKAN=OFF builds; brimir-gpu links it.

add_library(brimir-gpu-common STATIC
    output_policy.cpp
    vdp1_shadow.cpp
    vdp1_sync_summary.cpp
    gpu_vdp_renderer_core.cpp
)

# Consumers include "gpu/common/...".
target_include_directories(brimir-gpu-common PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_compile_features(brimir-gpu-common PUBLIC cxx_std_20)
target_link_libraries(brimir-gpu-common PUBLIC brimir-vdp2-front brimir-vdp1-front brimir::brimir-core)

# BRIMIR_GPU_RENDERER: a GPU renderer is built (Vulkan, OpenGL or both); guards what they share, e.g. CoreWrapper's
# install path. The API-specific guards stay BRIMIR_VULKAN (brimir-gpu) and BRIMIR_OPENGL (brimir-gl).
if(BRIMIR_VULKAN OR BRIMIR_OPENGL)
    target_compile_definitions(brimir-gpu-common PUBLIC BRIMIR_GPU_RENDERER=1)
endif()

# Keep it out of the core's dynamic symbol table on ELF/Mach-O, like brimir-gpu.
set_target_properties(brimir-gpu-common PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# MSVC: its code in .text$b0, right after the core's (src/core/CMakeLists.txt, BRIMIR_CORE_CODE_SECTION).
brimir_code_section(brimir-gpu-common gpu_front.h)

if(MSVC)
    set_target_properties(brimir-gpu-common PROPERTIES FOLDER "Brimir")
endif()
